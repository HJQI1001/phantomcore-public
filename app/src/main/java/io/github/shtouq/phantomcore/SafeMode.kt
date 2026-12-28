package io.github.shtouq.phantomcore

import android.content.Context
import android.system.Os
import io.github.shtouq.phantomcore.ksu.KsuRepository
import io.github.shtouq.phantomcore.ksu.ModuleInstaller
import org.json.JSONObject
import java.io.File
import java.io.FileOutputStream
import java.nio.file.Files
import java.nio.file.StandardCopyOption

/**
 * SafeMode —— 一键防变砖安全模式。
 * 置位 files/instances/<instanceId>/safe_mode.flag 后，启动阶段跳过全部模块 Overlay 层、
 * Zygisk 与 KSU 提权，并置位运行态解除封存标记，同时完整保留用户已保存策略、模块目录与 userdata。
 */
object SafeMode {
    const val DEFAULT_INSTANCE = "default"
    private val INSTANCE_REGEX = Regex("^[A-Za-z0-9][A-Za-z0-9._-]{0,63}$")

    fun instanceIdValid(instanceId: String): Boolean = INSTANCE_REGEX.matches(instanceId)

    fun instanceDir(ctx: Context, instanceId: String = DEFAULT_INSTANCE): File {
        val id = if (instanceIdValid(instanceId)) instanceId else DEFAULT_INSTANCE
        val base = File(ctx.filesDir, "instances")
        val dir = File(base, id)
        if (!dir.canonicalPath.startsWith(base.canonicalPath + File.separator)) {
            throw SecurityException("invalid instance path")
        }
        return dir
    }

    private fun flagFile(ctx: Context, instanceId: String): File =
        File(instanceDir(ctx, instanceId), "safe_mode.flag")

    private fun runtimeActiveFile(ctx: Context): File =
        File(ctx.filesDir, "run/safe_mode.active")

    private fun writeAtomic(target: File, content: String) {
        target.parentFile?.mkdirs()
        val tmp = File(target.parentFile, "${target.name}.tmp.${android.os.Process.myPid()}")
        FileOutputStream(tmp).use { fos ->
            fos.write(content.toByteArray(Charsets.UTF_8))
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

    fun isEnabled(ctx: Context, instanceId: String = DEFAULT_INSTANCE): Boolean {
        return try {
            flagFile(ctx, instanceId).isFile
        } catch (_: Throwable) {
            false
        }
    }

    /** 运行态抑制：清空 run/ 下生效的 KSU 与 Overlay 配置，不删除任何持久化资产与 userdata */
    fun applyRuntimeSuppression(ctx: Context) {
        val ksuRun = File(ctx.filesDir, "run/ksu_policy.cfg")
        val ovlRun = File(ctx.filesDir, "run/overlay.cfg")
        val safeRun = runtimeActiveFile(ctx)
        writeAtomic(ksuRun, "legacy_prctl=0\n")
        writeAtomic(ovlRun, "")
        writeAtomic(safeRun, "1\n")
        CtlClient.call(ctx.filesDir.absolutePath, CtlClient.CMD_KSU_SYNC, "legacy_prctl=0\n")
        CtlClient.call(ctx.filesDir.absolutePath, CtlClient.CMD_OVL_RELOAD)
    }

    /** 退出安全模式时清除运行态抑制标记 */
    fun clearRuntimeSuppression(ctx: Context) {
        try { runtimeActiveFile(ctx).delete() } catch (_: Throwable) {}
    }

    /** 一键进入安全模式：置位持久标记并立即抑制运行态补丁、模块与 Root */
    fun disableAllPatchesAndRoot(ctx: Context, instanceId: String = DEFAULT_INSTANCE): Boolean {
        if (!instanceIdValid(instanceId)) return false
        return try {
            val payload = JSONObject()
                .put("enabled", true)
                .put("instanceId", instanceId)
                .put("updatedAtMs", System.currentTimeMillis())
                .toString()
            writeAtomic(flagFile(ctx, instanceId), payload)
            applyRuntimeSuppression(ctx)
            true
        } catch (_: Throwable) {
            false
        }
    }

    /** 解除安全模式并恢复用户原本保存的 KSU 策略与模块 Overlay 配置 */
    fun clear(ctx: Context, instanceId: String = DEFAULT_INSTANCE): Boolean {
        if (!instanceIdValid(instanceId)) return false
        return try {
            val f = flagFile(ctx, instanceId)
            if (f.exists()) f.delete()
            clearRuntimeSuppression(ctx)
            KsuRepository.syncLocalPolicyFile(ctx)
            val saved = KsuRepository.load(ctx)
            CtlClient.call(ctx.filesDir.absolutePath, CtlClient.CMD_KSU_SYNC, KsuRepository.serialize(saved))
            ModuleInstaller.syncOverlayModules(ctx)
            true
        } catch (_: Throwable) {
            false
        }
    }

    fun statusJson(ctx: Context, instanceId: String = DEFAULT_INSTANCE): String {
        return JSONObject()
            .put("instanceId", instanceId)
            .put("enabled", isEnabled(ctx, instanceId))
            .put("runtimeActive", runtimeActiveFile(ctx).isFile)
            .toString()
    }
}
