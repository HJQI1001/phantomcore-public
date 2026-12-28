package io.github.shtouq.phantomcore

import android.content.Context
import android.content.pm.ApplicationInfo
import android.system.Os
import io.github.shtouq.phantomcore.ksu.ModuleInstaller
import org.json.JSONArray
import org.json.JSONObject
import java.io.File
import java.io.FileOutputStream
import java.nio.file.Files
import java.nio.file.StandardCopyOption
import java.security.MessageDigest
import java.util.UUID

/**
 * RecoveryManager —— 事务级 Recovery v3（原子 journal + 回滚快照 + 自动保留清理）。
 * 状态机：STAGING -> VERIFYING -> APPLYING -> COMMITTED（中断或异常 -> ROLLED_BACK -> FAILED）。
 * 所有 journal.json 与 retention.json 均经「临时文件 -> fsync -> ATOMIC_MOVE」原子落盘。
 */
object RecoveryManager {
    const val STATE_STAGING = "STAGING"
    const val STATE_VERIFYING = "VERIFYING"
    const val STATE_APPLYING = "APPLYING"
    const val STATE_COMMITTED = "COMMITTED"
    const val STATE_ROLLED_BACK = "ROLLED_BACK"
    const val STATE_FAILED = "FAILED"

    const val RETENTION_MAX_AGE_MS = 7L * 24L * 3600L * 1000L
    const val MIN_COLD_BOOTS = 3
    private const val MAX_PATCH_BYTES = 1024 * 1024

    data class TxnResult(
        val ok: Boolean,
        val state: String,
        val txnId: String,
        val snapshotId: String,
        val message: String
    )

    data class BackupInfo(
        val snapshotId: String,
        val txnId: String,
        val kind: String,
        val createdAtMs: Long,
        val pinnedByUser: Boolean
    )

    data class RetentionState(
        val successfulColdBoots: Int = 0,
        val lastBootSucceeded: Boolean = false,
        val lastBootAtMs: Long = 0L,
        val backups: List<BackupInfo> = emptyList()
    )

    private fun txnDir(ctx: Context, instanceId: String): File =
        File(SafeMode.instanceDir(ctx, instanceId), "txn")

    private fun journalFile(ctx: Context, instanceId: String): File =
        File(txnDir(ctx, instanceId), "journal.json")

    private fun retentionFile(ctx: Context, instanceId: String): File =
        File(txnDir(ctx, instanceId), "retention.json")

    private fun logFile(ctx: Context, instanceId: String): File =
        File(txnDir(ctx, instanceId), "recovery-install.log")

    private fun snapshotsDir(ctx: Context, instanceId: String): File =
        File(txnDir(ctx, instanceId), "snapshots")

    private fun stagingDir(ctx: Context, instanceId: String): File =
        File(txnDir(ctx, instanceId), "staging")

    private fun writeAtomicBytes(target: File, data: ByteArray) {
        target.parentFile?.mkdirs()
        val tmp = File(target.parentFile, "${target.name}.tmp.${android.os.Process.myPid()}")
        FileOutputStream(tmp).use { fos ->
            fos.write(data)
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

    private fun writeAtomicText(target: File, text: String) {
        writeAtomicBytes(target, text.toByteArray(Charsets.UTF_8))
    }

    private fun sha256Hex(bytes: ByteArray): String {
        val md = MessageDigest.getInstance("SHA-256")
        val d = md.digest(bytes)
        val sb = StringBuilder(d.size * 2)
        for (b in d) {
            val v = b.toInt() and 0xFF
            sb.append("0123456789abcdef"[v ushr 4])
            sb.append("0123456789abcdef"[v and 0x0F])
        }
        return sb.toString()
    }

    private fun sha256File(f: File): String = sha256Hex(f.readBytes())

    private fun appendLog(ctx: Context, instanceId: String, level: String, txnId: String, msg: String) {
        try {
            val lf = logFile(ctx, instanceId)
            lf.parentFile?.mkdirs()
            val line = "${System.currentTimeMillis()} [$level] txn=$txnId $msg\n"
            FileOutputStream(lf, true).use { fos ->
                fos.write(line.toByteArray(Charsets.UTF_8))
                fos.fd.sync()
            }
        } catch (_: Throwable) {
        }
    }

    private fun newId(prefix: String): String {
        val rand = UUID.randomUUID().toString().replace("-", "").take(8)
        return "${prefix}_${System.currentTimeMillis()}_$rand"
    }

    private fun guestPathValid(gp: String): Boolean {
        if (!gp.startsWith("/") || gp.length < 2 || gp.length > 255 || gp.endsWith("/")) return false
        if (gp.contains('\\') || gp.any { it.code < 0x21 || it.code > 0x7E }) return false
        val segs = gp.split('/')
        if (segs.any { it == ".." }) return false
        if (gp == "/proc" || gp.startsWith("/proc/") ||
            gp == "/sys" || gp.startsWith("/sys/") ||
            gp == "/dev" || gp.startsWith("/dev/")) {
            return false
        }
        return true
    }

    private fun resolveTargetInsideRootfs(ctx: Context, guestPath: String): File {
        if (!guestPathValid(guestPath)) throw IllegalArgumentException("invalid guestPath: $guestPath")
        val rootfs = RootfsInstaller.rootfsDir(ctx)
        val target = File(rootfs, guestPath.removePrefix("/"))
        if (!target.canonicalPath.startsWith(rootfs.canonicalPath + File.separator)) {
            throw SecurityException("guestPath escapes rootfs: $guestPath")
        }
        return target
    }

    private fun writeJournal(
        ctx: Context,
        instanceId: String,
        txnId: String,
        kind: String,
        state: String,
        snapshotId: String,
        previousState: String = "",
        error: String = "",
        verifiedBaselineHashes: Boolean = false
    ) {
        val obj = JSONObject()
            .put("txnId", txnId)
            .put("instanceId", instanceId)
            .put("kind", kind)
            .put("state", state)
            .put("snapshotId", snapshotId)
            .put("previousState", previousState)
            .put("error", error)
            .put("verifiedBaselineHashes", verifiedBaselineHashes)
            .put("updatedAtMs", System.currentTimeMillis())
        writeAtomicText(journalFile(ctx, instanceId), obj.toString(2) + "\n")
    }

    fun loadRetention(ctx: Context, instanceId: String = SafeMode.DEFAULT_INSTANCE): RetentionState {
        val f = retentionFile(ctx, instanceId)
        if (!f.isFile) return RetentionState()
        return try {
            val obj = JSONObject(f.readText(Charsets.UTF_8))
            val arr = obj.optJSONArray("backups") ?: JSONArray()
            val list = mutableListOf<BackupInfo>()
            for (i in 0 until arr.length()) {
                val it = arr.getJSONObject(i)
                list.add(
                    BackupInfo(
                        snapshotId = it.getString("snapshotId"),
                        txnId = it.optString("txnId", ""),
                        kind = it.optString("kind", "patch"),
                        createdAtMs = it.getLong("createdAtMs"),
                        pinnedByUser = it.optBoolean("pinnedByUser", false)
                    )
                )
            }
            RetentionState(
                successfulColdBoots = obj.optInt("successfulColdBoots", 0),
                lastBootSucceeded = obj.optBoolean("lastBootSucceeded", false),
                lastBootAtMs = obj.optLong("lastBootAtMs", 0L),
                backups = list
            )
        } catch (_: Throwable) {
            RetentionState()
        }
    }

    private fun saveRetention(ctx: Context, instanceId: String, st: RetentionState) {
        val arr = JSONArray()
        for (b in st.backups) {
            arr.put(
                JSONObject()
                    .put("snapshotId", b.snapshotId)
                    .put("txnId", b.txnId)
                    .put("kind", b.kind)
                    .put("createdAtMs", b.createdAtMs)
                    .put("pinnedByUser", b.pinnedByUser)
            )
        }
        val obj = JSONObject()
            .put("successfulColdBoots", st.successfulColdBoots)
            .put("lastBootSucceeded", st.lastBootSucceeded)
            .put("lastBootAtMs", st.lastBootAtMs)
            .put("backups", arr)
        writeAtomicText(retentionFile(ctx, instanceId), obj.toString(2) + "\n")
    }

    private fun registerBackup(ctx: Context, instanceId: String, info: BackupInfo) {
        val cur = loadRetention(ctx, instanceId)
        val filtered = cur.backups.filterNot { it.snapshotId == info.snapshotId }
        saveRetention(ctx, instanceId, cur.copy(backups = filtered + info))
    }

    private fun copyDirRecursive(src: File, dst: File) {
        if (!src.exists()) return
        if (src.isDirectory) {
            dst.mkdirs()
            src.listFiles()?.forEach { child ->
                copyDirRecursive(child, File(dst, child.name))
            }
        } else if (src.isFile) {
            writeAtomicBytes(dst, src.readBytes())
        }
    }

    /** 基于快照清单逐项恢复并校验基线 SHA-256 */
    private fun restoreSnapshot(ctx: Context, instanceId: String, snapshotId: String): Boolean {
        if (snapshotId.isEmpty()) return false
        val snapDir = File(snapshotsDir(ctx, instanceId), snapshotId)
        val manifestFile = File(snapDir, "manifest.json")
        if (!manifestFile.isFile) return false
        val manifest = JSONObject(manifestFile.readText(Charsets.UTF_8))
        val kind = manifest.optString("kind", "patch")
        if (kind == "module") {
            val modsDst = File(ctx.filesDir, "modules")
            val modsBak = File(snapDir, "modules")
            if (modsDst.exists()) modsDst.deleteRecursively()
            if (modsBak.exists()) copyDirRecursive(modsBak, modsDst)
            val ovlDst = File(ctx.filesDir, "run/overlay.cfg")
            val ovlBak = File(snapDir, "overlay.cfg")
            if (ovlBak.isFile) writeAtomicBytes(ovlDst, ovlBak.readBytes()) else ovlDst.delete()
            val polDst = File(ctx.filesDir, "ksu/policy.cfg")
            val polBak = File(snapDir, "policy.cfg")
            if (polBak.isFile) writeAtomicBytes(polDst, polBak.readBytes()) else polDst.delete()
            CtlClient.call(ctx.filesDir.absolutePath, CtlClient.CMD_OVL_RELOAD)
            return true
        }
        val entries = manifest.optJSONArray("entries") ?: JSONArray()
        var allMatch = true
        for (i in 0 until entries.length()) {
            val ent = entries.getJSONObject(i)
            val gp = ent.getString("guestPath")
            val existed = ent.getBoolean("existed")
            val expectedSha = ent.optString("sha256", "")
            val target = resolveTargetInsideRootfs(ctx, gp)
            if (!existed) {
                if (target.exists() && !target.delete()) allMatch = false
            } else {
                val backup = File(snapDir, "files/${i}.bin")
                if (!backup.isFile) {
                    allMatch = false
                    continue
                }
                val data = backup.readBytes()
                writeAtomicBytes(target, data)
                if (expectedSha.isNotEmpty() && sha256File(target) != expectedSha) {
                    allMatch = false
                }
            }
        }
        return allMatch
    }

    /** 声明式补丁事务：STAGING -> VERIFYING -> APPLYING -> COMMITTED（debuggable 支持中断注入） */
    fun applyDeclarativePatch(
        ctx: Context,
        patchFile: File,
        instanceId: String = SafeMode.DEFAULT_INSTANCE,
        faultStage: String = "",
        simulateCrash: Boolean = false
    ): TxnResult {
        val txnId = newId("txn")
        val snapshotId = newId("snap")
        val isDebuggable = (ctx.applicationInfo.flags and ApplicationInfo.FLAG_DEBUGGABLE) != 0
        if (!SafeMode.instanceIdValid(instanceId)) {
            return TxnResult(false, STATE_FAILED, txnId, "", "invalid instanceId")
        }
        if (!patchFile.isFile || patchFile.length() > MAX_PATCH_BYTES) {
            return TxnResult(false, STATE_FAILED, txnId, "", "patch file missing or oversize")
        }
        val stg = stagingDir(ctx, instanceId)
        try {
            stg.deleteRecursively()
            stg.mkdirs()
            writeJournal(ctx, instanceId, txnId, "patch", STATE_STAGING, snapshotId)
            appendLog(ctx, instanceId, STATE_STAGING, txnId, "patch=${patchFile.name}")

            val staged = File(stg, "patch.json")
            val raw = patchFile.readBytes()
            writeAtomicBytes(staged, raw)

            writeJournal(ctx, instanceId, txnId, "patch", STATE_VERIFYING, snapshotId)
            val obj = JSONObject(String(raw, Charsets.UTF_8))
            val filesArr = obj.getJSONArray("files")
            if (filesArr.length() == 0) throw IllegalArgumentException("empty patch files")

            val snapDir = File(snapshotsDir(ctx, instanceId), snapshotId)
            val snapFiles = File(snapDir, "files")
            snapFiles.mkdirs()
            val manifestEntries = JSONArray()
            val pendingWrites = mutableListOf<Pair<File, ByteArray>>()
            for (i in 0 until filesArr.length()) {
                val item = filesArr.getJSONObject(i)
                val gp = item.getString("guestPath")
                val content = item.getString("content").toByteArray(Charsets.UTF_8)
                val target = resolveTargetInsideRootfs(ctx, gp)
                val existed = target.isFile
                val entry = JSONObject().put("guestPath", gp).put("existed", existed)
                if (existed) {
                    val orig = target.readBytes()
                    entry.put("sha256", sha256Hex(orig))
                    writeAtomicBytes(File(snapFiles, "${i}.bin"), orig)
                }
                manifestEntries.put(entry)
                pendingWrites.add(target to content)
            }
            val manifest = JSONObject()
                .put("kind", "patch")
                .put("txnId", txnId)
                .put("snapshotId", snapshotId)
                .put("entries", manifestEntries)
            writeAtomicText(File(snapDir, "manifest.json"), manifest.toString(2) + "\n")
            appendLog(ctx, instanceId, STATE_VERIFYING, txnId, "snapshot=$snapshotId count=${pendingWrites.size}")

            writeJournal(ctx, instanceId, txnId, "patch", STATE_APPLYING, snapshotId)
            appendLog(ctx, instanceId, STATE_APPLYING, txnId, "applying changes")

            if (isDebuggable && simulateCrash && faultStage == STATE_APPLYING) {
                // 仅 debuggable 验收使用：写入半成品后直接返回，保留 journal 在 APPLYING 以验证重启自动回滚
                val (firstTarget, _) = pendingWrites.first()
                writeAtomicBytes(firstTarget, "PARTIAL_CRASH_WRITE_UNCOMMITTED\n".toByteArray(Charsets.UTF_8))
                appendLog(ctx, instanceId, STATE_APPLYING, txnId, "injected crash interrupt")
                return TxnResult(false, STATE_APPLYING, txnId, snapshotId, "crash injected at APPLYING")
            }

            for ((target, bytes) in pendingWrites) {
                writeAtomicBytes(target, bytes)
            }
            registerBackup(
                ctx,
                instanceId,
                BackupInfo(snapshotId, txnId, "patch", System.currentTimeMillis(), false)
            )
            writeJournal(ctx, instanceId, txnId, "patch", STATE_COMMITTED, snapshotId)
            stg.deleteRecursively()
            appendLog(ctx, instanceId, STATE_COMMITTED, txnId, "snapshot=$snapshotId committed")
            return TxnResult(true, STATE_COMMITTED, txnId, snapshotId, "committed")
        } catch (t: Throwable) {
            val rbOk = try { restoreSnapshot(ctx, instanceId, snapshotId) } catch (_: Throwable) { false }
            val reason = t.message ?: t.javaClass.simpleName
            writeJournal(ctx, instanceId, txnId, "patch", STATE_ROLLED_BACK, snapshotId, STATE_APPLYING, reason, rbOk)
            appendLog(ctx, instanceId, STATE_ROLLED_BACK, txnId, "reason=$reason verified=$rbOk")
            appendLog(ctx, instanceId, STATE_FAILED, txnId, "aborted reason=$reason")
            stg.deleteRecursively()
            return TxnResult(false, STATE_ROLLED_BACK, txnId, snapshotId, reason)
        }
    }

    /** Magisk/KSU 模块安装事务：应用前备份 modules + overlay.cfg + policy.cfg，失败自动回滚 */
    fun installModuleTransaction(
        ctx: Context,
        zipFile: File,
        instanceId: String = SafeMode.DEFAULT_INSTANCE
    ): TxnResult {
        val txnId = newId("txn")
        val snapshotId = newId("snap")
        val stg = stagingDir(ctx, instanceId)
        try {
            stg.deleteRecursively()
            stg.mkdirs()
            writeJournal(ctx, instanceId, txnId, "module", STATE_STAGING, snapshotId)
            appendLog(ctx, instanceId, STATE_STAGING, txnId, "zip=${zipFile.name}")

            writeJournal(ctx, instanceId, txnId, "module", STATE_VERIFYING, snapshotId)
            val snapDir = File(snapshotsDir(ctx, instanceId), snapshotId)
            snapDir.mkdirs()
            copyDirRecursive(File(ctx.filesDir, "modules"), File(snapDir, "modules"))
            val ovl = File(ctx.filesDir, "run/overlay.cfg")
            if (ovl.isFile) writeAtomicBytes(File(snapDir, "overlay.cfg"), ovl.readBytes())
            val pol = File(ctx.filesDir, "ksu/policy.cfg")
            if (pol.isFile) writeAtomicBytes(File(snapDir, "policy.cfg"), pol.readBytes())
            writeAtomicText(
                File(snapDir, "manifest.json"),
                JSONObject().put("kind", "module").put("txnId", txnId).put("snapshotId", snapshotId).toString(2)
            )

            writeJournal(ctx, instanceId, txnId, "module", STATE_APPLYING, snapshotId)
            val res = ModuleInstaller.install(ctx, zipFile)
            if (!res.ok) throw IllegalStateException(res.message)

            registerBackup(
                ctx,
                instanceId,
                BackupInfo(snapshotId, txnId, "module", System.currentTimeMillis(), false)
            )
            writeJournal(ctx, instanceId, txnId, "module", STATE_COMMITTED, snapshotId)
            stg.deleteRecursively()
            appendLog(ctx, instanceId, STATE_COMMITTED, txnId, "module=${res.moduleId}")
            return TxnResult(true, STATE_COMMITTED, txnId, snapshotId, res.message)
        } catch (t: Throwable) {
            val rbOk = try { restoreSnapshot(ctx, instanceId, snapshotId) } catch (_: Throwable) { false }
            val reason = t.message ?: t.javaClass.simpleName
            writeJournal(ctx, instanceId, txnId, "module", STATE_ROLLED_BACK, snapshotId, STATE_APPLYING, reason, rbOk)
            appendLog(ctx, instanceId, STATE_ROLLED_BACK, txnId, "module rollback reason=$reason verified=$rbOk")
            appendLog(ctx, instanceId, STATE_FAILED, txnId, "module aborted reason=$reason")
            stg.deleteRecursively()
            return TxnResult(false, STATE_ROLLED_BACK, txnId, snapshotId, reason)
        }
    }

    /** 启动阶段自动检查未提交事务并回滚至基线快照 */
    fun recoverUnfinishedOnBoot(ctx: Context, instanceId: String = SafeMode.DEFAULT_INSTANCE): String {
        val jf = journalFile(ctx, instanceId)
        if (!jf.isFile) return "CLEAN"
        return try {
            val obj = JSONObject(jf.readText(Charsets.UTF_8))
            val state = obj.optString("state", "")
            val txnId = obj.optString("txnId", "")
            val kind = obj.optString("kind", "patch")
            val snapId = obj.optString("snapshotId", "")
            if (state == STATE_STAGING || state == STATE_VERIFYING || state == STATE_APPLYING) {
                val rbOk = restoreSnapshot(ctx, instanceId, snapId)
                stagingDir(ctx, instanceId).deleteRecursively()
                val err = "interrupted_during_${state}_auto_rolled_back"
                writeJournal(ctx, instanceId, txnId, kind, STATE_ROLLED_BACK, snapId, state, err, rbOk)
                appendLog(ctx, instanceId, STATE_ROLLED_BACK, txnId, "$err verified=$rbOk")
                appendLog(ctx, instanceId, STATE_FAILED, txnId, err)
                STATE_ROLLED_BACK
            } else {
                state.ifEmpty { "CLEAN" }
            }
        } catch (_: Throwable) {
            "ERROR"
        }
    }

    fun recordColdBootResult(
        ctx: Context,
        succeeded: Boolean,
        instanceId: String = SafeMode.DEFAULT_INSTANCE
    ) {
        val cur = loadRetention(ctx, instanceId)
        val next = if (succeeded) {
            cur.copy(
                successfulColdBoots = cur.successfulColdBoots + 1,
                lastBootSucceeded = true,
                lastBootAtMs = System.currentTimeMillis()
            )
        } else {
            cur.copy(lastBootSucceeded = false)
        }
        saveRetention(ctx, instanceId, next)
    }

    fun setBackupPinned(
        ctx: Context,
        snapshotId: String,
        pinned: Boolean,
        instanceId: String = SafeMode.DEFAULT_INSTANCE
    ): Boolean {
        val cur = loadRetention(ctx, instanceId)
        var found = false
        val updated = cur.backups.map {
            if (it.snapshotId == snapshotId) {
                found = true
                it.copy(pinnedByUser = pinned)
            } else it
        }
        if (!found) return false
        saveRetention(ctx, instanceId, cur.copy(backups = updated))
        return true
    }

    /** 仅在停机阶段调用：清理未置顶且满足 age > 7 天 && successfulColdBoots >= 3 && lastBootSucceeded 的旧快照 */
    fun pruneExpiredBackupsOnShutdown(
        ctx: Context,
        instanceId: String = SafeMode.DEFAULT_INSTANCE,
        nowMs: Long = System.currentTimeMillis()
    ): Int {
        val cur = loadRetention(ctx, instanceId)
        if (!cur.lastBootSucceeded || cur.successfulColdBoots < MIN_COLD_BOOTS) return 0
        val kept = mutableListOf<BackupInfo>()
        var pruned = 0
        for (b in cur.backups) {
            val expired = !b.pinnedByUser && nowMs > b.createdAtMs && (nowMs - b.createdAtMs) > RETENTION_MAX_AGE_MS
            if (expired) {
                val dir = File(snapshotsDir(ctx, instanceId), b.snapshotId)
                if (dir.exists()) dir.deleteRecursively()
                appendLog(ctx, instanceId, "PRUNED", b.txnId, "snapshot=${b.snapshotId}")
                pruned++
            } else {
                kept.add(b)
            }
        }
        if (pruned > 0) saveRetention(ctx, instanceId, cur.copy(backups = kept))
        return pruned
    }

    /** 仅 debuggable 验收使用：调整保留记录时间与冷启计数以确定性验证 7 天自动清理 */
    fun adjustRetentionForTest(
        ctx: Context,
        snapshotId: String,
        ageDays: Long,
        coldBoots: Int,
        lastBootOk: Boolean,
        instanceId: String = SafeMode.DEFAULT_INSTANCE
    ): Boolean {
        val isDebuggable = (ctx.applicationInfo.flags and ApplicationInfo.FLAG_DEBUGGABLE) != 0
        if (!isDebuggable) return false
        val cur = loadRetention(ctx, instanceId)
        val newCreated = System.currentTimeMillis() - ageDays * 24L * 3600L * 1000L
        var found = false
        val updated = cur.backups.map {
            if (it.snapshotId == snapshotId) {
                found = true
                it.copy(createdAtMs = newCreated)
            } else it
        }
        if (snapshotId.isNotEmpty() && !found) return false
        saveRetention(
            ctx,
            instanceId,
            cur.copy(
                successfulColdBoots = coldBoots,
                lastBootSucceeded = lastBootOk,
                backups = if (snapshotId.isNotEmpty()) updated else cur.backups
            )
        )
        return true
    }

    fun statusJson(ctx: Context, instanceId: String = SafeMode.DEFAULT_INSTANCE): String {
        val ret = loadRetention(ctx, instanceId)
        val jf = journalFile(ctx, instanceId)
        val jObj = if (jf.isFile) {
            try { JSONObject(jf.readText(Charsets.UTF_8)) } catch (_: Throwable) { JSONObject() }
        } else JSONObject().put("state", "CLEAN")
        val arr = JSONArray()
        for (b in ret.backups) {
            arr.put(
                JSONObject()
                    .put("snapshotId", b.snapshotId)
                    .put("txnId", b.txnId)
                    .put("kind", b.kind)
                    .put("createdAtMs", b.createdAtMs)
                    .put("pinnedByUser", b.pinnedByUser)
            )
        }
        return JSONObject()
            .put("instanceId", instanceId)
            .put("safeMode", SafeMode.isEnabled(ctx, instanceId))
            .put("journal", jObj)
            .put("successfulColdBoots", ret.successfulColdBoots)
            .put("lastBootSucceeded", ret.lastBootSucceeded)
            .put("backups", arr)
            .toString()
    }
}
