package io.github.shtouq.phantomcore.ksu

import android.content.Context
import android.system.Os
import io.github.shtouq.phantomcore.CtlClient
import java.io.File
import java.io.FileOutputStream

/**
 * KsuRepository —— 宿主机无痕 KernelSU 策略本地私有存储与 ctl.sock 同步层。
 * 策略保存在 App 私有目录 files/ksu/policy.cfg（0600），运行时通过 PC_CTL_KSU_SYNC 原子同步；
 * Guest 磁盘零 su 二进制、零管理器 APK。
 */
object KsuRepository {
    const val FLAG_ALLOW_SU = 1
    const val FLAG_UMOUNT_MODULES = 2
    const val MAX_PROFILES = 64

    private val SAFE_TEXT = Regex("^[A-Za-z0-9._:/-]{0,127}$")
    private val SAFE_DOMAIN = Regex("^[A-Za-z0-9._:/-]{0,63}$")

    data class KsuProfile(
        val uid: Int,
        val flags: Int,
        val targetUid: Int = 0,
        val targetGid: Int = 0,
        val capEffective: Long = 0L,
        val packageName: String = "",
        val selinuxDomain: String = "u:r:shell:s0"
    )

    data class KsuPolicy(
        val legacyPrctl: Boolean = false,
        val profiles: List<KsuProfile> = emptyList()
    )

    data class SyncResult(
        val ok: Boolean,
        val liveSynced: Boolean,
        val message: String
    )

    private fun storeFile(ctx: Context): File = File(ctx.filesDir, "ksu/policy.cfg")
    private fun runFile(ctx: Context): File = File(ctx.filesDir, "run/ksu_policy.cfg")

    /** 校验策略字段合法性，拒收越界标志与非安全字符 */
    fun validate(policy: KsuPolicy): String? {
        if (policy.profiles.size > MAX_PROFILES) return "profile count exceeds $MAX_PROFILES"
        for (p in policy.profiles) {
            if (p.uid < 0 || p.targetUid < 0 || p.targetGid < 0) return "uid must be non-negative"
            if ((p.flags and 3.inv()) != 0) return "invalid flags for uid=${p.uid}"
            if (!SAFE_TEXT.matches(p.packageName)) return "invalid package chars for uid=${p.uid}"
            if (!SAFE_DOMAIN.matches(p.selinuxDomain)) return "invalid selinux domain for uid=${p.uid}"
        }
        return null
    }

    /** 序列化为与 native/include/pc/pc_ksu.h 严格一致的文本格式 */
    fun serialize(policy: KsuPolicy): String {
        val sb = StringBuilder()
        sb.append("legacy_prctl=").append(if (policy.legacyPrctl) "1" else "0").append('\n')
        for (p in policy.profiles) {
            val hex = java.lang.Long.toHexString(p.capEffective)
            sb.append("profile=")
                .append(p.uid).append(',')
                .append(p.flags).append(',')
                .append(p.targetUid).append(',')
                .append(p.targetGid).append(',')
                .append("0x").append(hex).append(',')
                .append(p.packageName).append(',')
                .append(p.selinuxDomain).append('\n')
        }
        return sb.toString()
    }

    /** 解析本地策略文本，忽略损坏行并默认关闭 legacy_prctl */
    fun parse(text: String): KsuPolicy {
        var legacy = false
        val list = mutableListOf<KsuProfile>()
        for (rawLine in text.lineSequence()) {
            val line = rawLine.trim()
            if (line.isEmpty() || line.startsWith("#")) continue
            if (line == "legacy_prctl=1") {
                legacy = true
            } else if (line == "legacy_prctl=0") {
                legacy = false
            } else if (line.startsWith("profile=")) {
                val parts = line.removePrefix("profile=").split(',')
                if (parts.size != 7) continue
                val uid = parts[0].toIntOrNull() ?: continue
                val flags = parts[1].toIntOrNull() ?: continue
                val tuid = parts[2].toIntOrNull() ?: continue
                val tgid = parts[3].toIntOrNull() ?: continue
                val capStr = parts[4].removePrefix("0x").removePrefix("0X")
                val cap = try { java.lang.Long.parseUnsignedLong(capStr, 16) } catch (_: Throwable) { continue }
                val pkg = parts[5]
                val dom = parts[6]
                if ((flags and 3.inv()) != 0 || !SAFE_TEXT.matches(pkg) || !SAFE_DOMAIN.matches(dom)) continue
                val idx = list.indexOfFirst { it.uid == uid }
                val item = KsuProfile(uid, flags, tuid, tgid, cap, pkg, dom)
                if (idx >= 0) list[idx] = item else if (list.size < MAX_PROFILES) list.add(item)
            }
        }
        return KsuPolicy(legacy, list)
    }

    private fun writeAtomic(target: File, content: String) {
        target.parentFile?.mkdirs()
        val tmp = File(target.parentFile, "${target.name}.tmp.${android.os.Process.myPid()}")
        FileOutputStream(tmp).use { fos ->
            fos.write(content.toByteArray(Charsets.UTF_8))
            fos.fd.sync()
        }
        try { Os.chmod(tmp.absolutePath, 0b110_000_000) } catch (_: Throwable) {}
        if (!tmp.renameTo(target)) {
            tmp.delete()
            throw IllegalStateException("atomic rename failed: ${target.name}")
        }
    }

    fun load(ctx: Context): KsuPolicy {
        val f = storeFile(ctx)
        if (!f.isFile) return KsuPolicy()
        return try { parse(f.readText(Charsets.UTF_8)) } catch (_: Throwable) { KsuPolicy() }
    }

    /** 监督进程启动前把私有持久化策略同步到 files/run/ksu_policy.cfg */
    fun syncLocalPolicyFile(ctx: Context) {
        val policy = load(ctx)
        val text = serialize(policy)
        try {
            writeAtomic(runFile(ctx), text)
        } catch (_: Throwable) {
        }
    }

    /** 保存到本地私有文件，并优先经 ctl.sock 实时同步给运行中的监督进程 */
    fun saveAndSync(ctx: Context, policy: KsuPolicy): SyncResult {
        val err = validate(policy)
        if (err != null) return SyncResult(false, false, err)
        val text = serialize(policy)
        return try {
            writeAtomic(storeFile(ctx), text)
            val (rc, body) = CtlClient.call(ctx.filesDir.absolutePath, CtlClient.CMD_KSU_SYNC, text)
            if (rc == 0) {
                SyncResult(true, true, "已保存并实时同步")
            } else if (rc == -1) {
                writeAtomic(runFile(ctx), text)
                SyncResult(true, false, "已保存本地（Guest 未运行，下次启动生效）")
            } else {
                SyncResult(false, false, "ctl 同步失败 rc=$rc: $body")
            }
        } catch (t: Throwable) {
            SyncResult(false, false, "保存失败: ${t.message}")
        }
    }

    fun fetchStatus(ctx: Context): Pair<Int, String> =
        CtlClient.call(ctx.filesDir.absolutePath, CtlClient.CMD_KSU_STATUS)

    fun reloadOverlay(ctx: Context): Pair<Int, String> =
        CtlClient.call(ctx.filesDir.absolutePath, CtlClient.CMD_OVL_RELOAD)
}
