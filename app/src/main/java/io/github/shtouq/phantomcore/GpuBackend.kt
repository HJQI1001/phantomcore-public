package io.github.shtouq.phantomcore

import android.content.ComponentName
import android.content.Context
import android.content.Intent
import android.content.ServiceConnection
import android.content.pm.ApplicationInfo
import android.os.Build
import android.os.IBinder
import android.os.Parcel
import android.util.Log
import io.github.shtouq.phantomcore.probe.QuirksMatcher
import org.json.JSONObject
import java.io.File
import java.util.concurrent.CountDownLatch
import java.util.concurrent.TimeUnit
import java.util.concurrent.atomic.AtomicBoolean
import java.util.concurrent.atomic.AtomicReference

/**
 * GpuBackend —— :gpu_probe 调度器与后端决策表（纯函数 decide，§5.2）。
 * 每次启动 Guest 前重新探测，结果原子写入 files/diag/gpu_probe.json。
 */
object GpuBackend {
    private const val TAG = "PC_GPUBE"
    private const val STAGE_TIMEOUT_MS = 5000L

    data class Caps(
        val vkOk: Boolean = false,
        val vkApiVersion: String = "",
        val vkDriverVersion: Long = 0L,
        val vkDevice: String = "",
        val vkExtAhb: Boolean = false,
        val vkExtTimelineSemaphore: Boolean = false,
        val vkExtDynamicRendering: Boolean = false,
        val vkExtExternalSemaphoreFd: Boolean = false,
        val vkAhbImportOk: Boolean = false,
        val vkCrashed: Boolean = false,
        val vkError: String = "",
        val hasGfxstream: Boolean = false,
        val glesOk: Boolean = false,
        val glesMajor: Int = 0,
        val glesMinor: Int = 0,
        val glesVersion: String = "",
        val glesRenderer: String = "",
        val softwareRenderer: Boolean = false,
        val eglExtGetNativeClientBuffer: Boolean = false,
        val eglExtImageNativeBuffer: Boolean = false,
        val glExtOesEglImage: Boolean = false,
        val eglExtNativeFenceSync: Boolean = false,
        val glesAhbImportOk: Boolean = false,
        val glesCrashed: Boolean = false,
        val glesError: String = ""
    )

    data class Decision(
        val selected: String,
        val reason: String,
        val degraded: Boolean,
        val forced: String = ""
    )

    /** 架构 §5.2 纯函数决策表：不得私自放宽 Vulkan 扩展要求 */
    fun decide(caps: Caps): Decision {
        val vkReady = !caps.vkCrashed &&
            caps.vkOk &&
            caps.vkExtAhb &&
            caps.vkExtTimelineSemaphore &&
            caps.vkExtDynamicRendering &&
            caps.vkExtExternalSemaphoreFd &&
            caps.vkAhbImportOk &&
            caps.hasGfxstream
        if (vkReady) {
            return Decision("vk", "vk_all_exts_and_gfxstream_ready", false)
        }
        val vkMiss = when {
            caps.vkCrashed -> "vk_probe_crashed"
            !caps.vkOk -> "vk_init_failed"
            !caps.vkExtAhb -> "missing_vk_ahb_ext"
            !caps.vkExtTimelineSemaphore -> "missing_vk_timeline_semaphore"
            !caps.vkExtDynamicRendering -> "missing_vk_dynamic_rendering"
            !caps.vkExtExternalSemaphoreFd -> "missing_vk_external_semaphore_fd"
            !caps.vkAhbImportOk -> "vk_ahb_import_failed"
            !caps.hasGfxstream -> "gfxstream_not_packaged"
            else -> "vk_unavailable"
        }
        if (!caps.glesCrashed && caps.glesOk && caps.glesMajor >= 3 && caps.glesAhbImportOk) {
            return Decision("gles", "$vkMiss;fallback_gles", false)
        }
        val glesMiss = when {
            caps.glesCrashed -> "gles_probe_crashed"
            !caps.glesOk -> "gles_init_failed"
            caps.glesMajor < 3 -> "gles_lt_3"
            !caps.glesAhbImportOk -> "gles_ahb_import_failed"
            else -> "gles_unavailable"
        }
        return Decision("shm", "$vkMiss;$glesMiss;fallback_shm", true)
    }

    /** 绑定 :gpu_probe 执行单个探测阶段，返回 (json, crashed) */
    private fun runStageInIsolatedProcess(
        context: Context,
        stage: String,
        diagDir: String,
        crashStage: String
    ): Pair<String?, Boolean> {
        val binderRef = AtomicReference<IBinder?>(null)
        val connected = CountDownLatch(1)
        val died = AtomicBoolean(false)
        val conn = object : ServiceConnection {
            override fun onServiceConnected(name: ComponentName?, service: IBinder?) {
                binderRef.set(service)
                connected.countDown()
            }

            override fun onServiceDisconnected(name: ComponentName?) {
                died.set(true)
            }
        }
        val intent = Intent(context, GpuProbeService::class.java)
        val bound = try {
            context.bindService(intent, conn, Context.BIND_AUTO_CREATE)
        } catch (t: Throwable) {
            Log.e(TAG, "bind :gpu_probe failed stage=$stage", t)
            false
        }
        if (!bound) return Pair(null, true)

        var json: String? = null
        var crashed = false
        try {
            if (!connected.await(STAGE_TIMEOUT_MS, TimeUnit.MILLISECONDS)) {
                crashed = true
                return Pair(null, true)
            }
            val b = binderRef.get() ?: return Pair(null, true)
            val deathDone = CountDownLatch(1)
            val recipient = IBinder.DeathRecipient {
                died.set(true)
                deathDone.countDown()
            }
            try {
                b.linkToDeath(recipient, 0)
            } catch (_: Throwable) {
                return Pair(null, true)
            }
            val data = Parcel.obtain()
            val reply = Parcel.obtain()
            try {
                data.writeInterfaceToken(GpuProbeService.DESCRIPTOR)
                data.writeString(stage)
                data.writeString(diagDir)
                data.writeString(crashStage)
                val ok = b.transact(GpuProbeService.TX_PROBE_STAGE, data, reply, 0)
                if (!ok) {
                    crashed = true
                } else {
                    reply.readException()
                    json = reply.readString()
                }
            } catch (t: Throwable) {
                Log.w(TAG, ":gpu_probe died during stage=$stage: $t")
                crashed = true
            } finally {
                data.recycle()
                reply.recycle()
                try { b.unlinkToDeath(recipient, 0) } catch (_: Throwable) {}
            }
            if (died.get()) crashed = true
        } finally {
            try { context.unbindService(conn) } catch (_: Throwable) {}
            // 留出短暂间隔确保旧隔离进程退出完毕再启动下一轮
            try { Thread.sleep(150) } catch (_: InterruptedException) {}
        }
        return Pair(json, crashed)
    }

    /** 执行双阶段隔离探测并原子写入 files/diag/gpu_probe.json */
    fun runIsolatedProbe(
        context: Context,
        forceOverride: String = "",
        crashProbeStage: String = ""
    ): Decision {
        val isDebuggable = (context.applicationInfo.flags and ApplicationInfo.FLAG_DEBUGGABLE) != 0
        val effForce = if (isDebuggable && forceOverride in setOf("vk", "gles", "shm")) forceOverride else ""
        val effCrash = if (isDebuggable && crashProbeStage in setOf("sys", "vk", "gles")) crashProbeStage else ""

        val diagDir = File(context.filesDir, "diag").apply { mkdirs() }
        val hasGfxstream = File(context.applicationInfo.nativeLibraryDir, "libgfxstream_backend.so").exists()

        // 阶段 0：宿主系统能力探测（内核/页大小/共享内存/pidfd/嵌套 Seccomp 四态）
        val sysStartNs = System.nanoTime()
        val (sysRaw, sysCrashed) = runStageInIsolatedProcess(context, "sys", diagDir.absolutePath, effCrash)
        val sysStageWallMs = (System.nanoTime() - sysStartNs) / 1_000_000.0
        val sysObj = try { if (!sysRaw.isNullOrBlank()) JSONObject(sysRaw) else null } catch (_: Throwable) { null }
        val kernelRelease = sysObj?.optString("kernel_release", "") ?: ""
        val socModel = sysObj?.optString("soc_model", "") ?: ""

        // 阶段 1：Vulkan 探测
        val (vkRaw, vkCrashed) = runStageInIsolatedProcess(context, "vk", diagDir.absolutePath, effCrash)
        val vkObj = try { if (!vkRaw.isNullOrBlank()) JSONObject(vkRaw) else null } catch (_: Throwable) { null }

        // 阶段 2：GLES 探测（无论 Vulkan 是否崩溃都在全新进程或重新绑定中独立执行）
        val (glesRaw, glesCrashed) = runStageInIsolatedProcess(context, "gles", diagDir.absolutePath, effCrash)
        val glesObj = try { if (!glesRaw.isNullOrBlank()) JSONObject(glesRaw) else null } catch (_: Throwable) { null }

        val caps = Caps(
            vkOk = vkObj?.optBoolean("vk_ok", false) ?: false,
            vkApiVersion = vkObj?.optString("vk_api_version", "") ?: "",
            vkDriverVersion = vkObj?.optLong("vk_driver_version", 0L) ?: 0L,
            vkDevice = vkObj?.optString("vk_device", "") ?: "",
            vkExtAhb = vkObj?.optBoolean("vk_ext_ahb", false) ?: false,
            vkExtTimelineSemaphore = vkObj?.optBoolean("vk_ext_timeline_semaphore", false) ?: false,
            vkExtDynamicRendering = vkObj?.optBoolean("vk_ext_dynamic_rendering", false) ?: false,
            vkExtExternalSemaphoreFd = vkObj?.optBoolean("vk_ext_external_semaphore_fd", false) ?: false,
            vkAhbImportOk = vkObj?.optBoolean("vk_ahb_import_ok", false) ?: false,
            vkCrashed = vkCrashed,
            vkError = vkObj?.optString("vk_error", "") ?: "",
            hasGfxstream = hasGfxstream,
            glesOk = glesObj?.optBoolean("gles_ok", false) ?: false,
            glesMajor = glesObj?.optInt("gles_major", 0) ?: 0,
            glesMinor = glesObj?.optInt("gles_minor", 0) ?: 0,
            glesVersion = glesObj?.optString("gles_version", "") ?: "",
            glesRenderer = glesObj?.optString("gles_renderer", "") ?: "",
            softwareRenderer = glesObj?.optBoolean("software_renderer", false) ?: false,
            eglExtGetNativeClientBuffer = glesObj?.optBoolean("egl_ext_get_native_client_buffer", false) ?: false,
            eglExtImageNativeBuffer = glesObj?.optBoolean("egl_ext_image_native_buffer", false) ?: false,
            glExtOesEglImage = glesObj?.optBoolean("gl_ext_oes_egl_image", false) ?: false,
            eglExtNativeFenceSync = glesObj?.optBoolean("egl_ext_native_fence_sync", false) ?: false,
            glesAhbImportOk = glesObj?.optBoolean("gles_ahb_import_ok", false) ?: false,
            glesCrashed = glesCrashed,
            glesError = glesObj?.optString("gles_error", "") ?: ""
        )

        val autoDecision = decide(caps)
        val (quirkRules, quirkSource) = QuirksMatcher.loadRules(context, isDebuggable)
        val quirkMatch = QuirksMatcher.match(quirkRules, kernelRelease, socModel, caps.glesRenderer, quirkSource)
        var quirkBlockedAggressive = false
        var disableHighRefresh = false
        val quirkAdjustedDecision = if (quirkMatch.matched) {
            when (quirkMatch.action) {
                "FORCE_SAFE_BACKEND" -> {
                    quirkBlockedAggressive = true
                    if (autoDecision.selected == "vk") {
                        val safeBackend = if (!caps.glesCrashed && caps.glesOk && caps.glesMajor >= 3 && caps.glesAhbImportOk) "gles" else "shm"
                        Decision(safeBackend, "quirk:${quirkMatch.ruleId}:${quirkMatch.action}", safeBackend == "shm")
                    } else {
                        Decision(autoDecision.selected, "quirk:${quirkMatch.ruleId}:${quirkMatch.action};${autoDecision.reason}", autoDecision.degraded)
                    }
                }
                "FORCE_GLES_TRANSLATE" -> {
                    if (autoDecision.selected == "vk" && !caps.glesCrashed && caps.glesOk && caps.glesMajor >= 3 && caps.glesAhbImportOk) {
                        Decision("gles", "quirk:${quirkMatch.ruleId}:${quirkMatch.action}", false)
                    } else {
                        autoDecision
                    }
                }
                "DISABLE_HIGH_REFRESH" -> {
                    disableHighRefresh = true
                    autoDecision
                }
                else -> autoDecision
            }
        } else {
            autoDecision
        }

        val finalDecision = if (effForce.isNotEmpty()) {
            Decision(effForce, "forced_by_debuggable_extra:${quirkAdjustedDecision.reason}", effForce == "shm", effForce)
        } else {
            quirkAdjustedDecision
        }

        val nowMs = System.currentTimeMillis()
        val recommendedGpuPath = when (quirkAdjustedDecision.selected) {
            "vk" -> 0
            "gles" -> 1
            else -> 2
        }
        val hostCapsDoc = JSONObject().apply {
            put("sys_ok", sysObj?.optBoolean("sys_ok", false) ?: false)
            put("sys_probe_crashed", sysCrashed)
            put("sys_probe_ms", sysObj?.optDouble("sys_probe_ms", -1.0) ?: -1.0)
            put("sys_stage_wall_ms", sysStageWallMs)
            put("empty_probe_app", sysObj?.optBoolean("empty_probe_app", false) ?: false)
            put("host_api_level", sysObj?.optInt("host_api_level", 0) ?: 0)
            put("host_page_size", sysObj?.optInt("host_page_size", 0) ?: 0)
            put("kernel_major", sysObj?.optInt("kernel_major", 0) ?: 0)
            put("kernel_minor", sysObj?.optInt("kernel_minor", 0) ?: 0)
            put("kernel_patch", sysObj?.optInt("kernel_patch", 0) ?: 0)
            put("kernel_release", kernelRelease)
            put("soc_model", socModel)
            put("cpu_core_count", sysObj?.optInt("cpu_core_count", 0) ?: 0)
            put("total_ram_bytes", sysObj?.optLong("total_ram_bytes", 0L) ?: 0L)
            put("total_swap_bytes", sysObj?.optLong("total_swap_bytes", 0L) ?: 0L)
            put("shm_backend", sysObj?.optInt("shm_backend", -1) ?: -1)
            put("has_pidfd_open", sysObj?.optInt("has_pidfd_open", 0) ?: 0)
            put("seccomp_reboot_res", sysObj?.optInt("seccomp_reboot_res", -1) ?: -1)
            put("seccomp_mount_res", sysObj?.optInt("seccomp_mount_res", -1) ?: -1)
            put("seccomp_prctl_res", sysObj?.optInt("seccomp_prctl_res", -1) ?: -1)
            put("seccomp_setresuid_res", sysObj?.optInt("seccomp_setresuid_res", -1) ?: -1)
            put("seccomp_reboot_name", sysObj?.optString("seccomp_reboot_name", "UNKNOWN") ?: "UNKNOWN")
            put("seccomp_mount_name", sysObj?.optString("seccomp_mount_name", "UNKNOWN") ?: "UNKNOWN")
            put("seccomp_prctl_name", sysObj?.optString("seccomp_prctl_name", "UNKNOWN") ?: "UNKNOWN")
            put("seccomp_setresuid_name", sysObj?.optString("seccomp_setresuid_name", "UNKNOWN") ?: "UNKNOWN")
            put("recommended_gpu_path", recommendedGpuPath)
            put("vk_api_version", caps.vkApiVersion)
            put("vk_has_ahb_ext", caps.vkExtAhb)
            put("vk_has_sync_fd", caps.vkExtExternalSemaphoreFd)
            put("host_gl_renderer", caps.glesRenderer)
            put("quirk_blocked_aggressive", quirkBlockedAggressive)
            put("quirk_reason_code", quirkMatch.ruleId)
            put("quirk_action", quirkMatch.action)
            put("quirk_source", quirkMatch.source)
            put("quirk_notice_key", quirkMatch.userNoticeKey)
            put("disable_high_refresh", disableHighRefresh)
            put("timestamp_ms", nowMs)
        }
        writeAtomic(File(diagDir, "host_caps.json"), hostCapsDoc.toString(2) + "\n")

        val doc = JSONObject().apply {
            put("selected", finalDecision.selected)
            put("auto_selected", quirkAdjustedDecision.selected)
            put("reason", finalDecision.reason)
            put("degraded", finalDecision.degraded)
            put("forced", effForce)
            put("crash_probe_extra", effCrash)
            put("quirk_rule_id", quirkMatch.ruleId)
            put("quirk_action", quirkMatch.action)
            put("quirk_blocked_aggressive", quirkBlockedAggressive)
            put("disable_high_refresh", disableHighRefresh)
            put("has_gfxstream", caps.hasGfxstream)
            put("vk_ok", caps.vkOk)
            put("vk_probe_crashed", caps.vkCrashed)
            put("vk_api_version", caps.vkApiVersion)
            put("vk_driver_version", caps.vkDriverVersion)
            put("vk_device", caps.vkDevice)
            put("vk_ext_ahb", caps.vkExtAhb)
            put("vk_ext_timeline_semaphore", caps.vkExtTimelineSemaphore)
            put("vk_ext_dynamic_rendering", caps.vkExtDynamicRendering)
            put("vk_ext_external_semaphore_fd", caps.vkExtExternalSemaphoreFd)
            put("vk_ahb_import_ok", caps.vkAhbImportOk)
            put("vk_error", caps.vkError)
            put("gles_ok", caps.glesOk)
            put("gles_probe_crashed", caps.glesCrashed)
            put("gles_major", caps.glesMajor)
            put("gles_minor", caps.glesMinor)
            put("gles_version", caps.glesVersion)
            put("gles_renderer", caps.glesRenderer)
            put("software_renderer", caps.softwareRenderer)
            put("egl_ext_get_native_client_buffer", caps.eglExtGetNativeClientBuffer)
            put("egl_ext_image_native_buffer", caps.eglExtImageNativeBuffer)
            put("gl_ext_oes_egl_image", caps.glExtOesEglImage)
            put("egl_ext_native_fence_sync", caps.eglExtNativeFenceSync)
            put("gles_ahb_import_ok", caps.glesAhbImportOk)
            put("gles_error", caps.glesError)
            put("build_fingerprint", Build.FINGERPRINT)
            put("timestamp_ms", nowMs)
        }
        writeAtomic(File(diagDir, "gpu_probe.json"), doc.toString(2) + "\n")
        Log.i(TAG, "probe done: selected=${finalDecision.selected} auto=${quirkAdjustedDecision.selected} quirk=${quirkMatch.ruleId} reason=${finalDecision.reason}")
        return finalDecision
    }

    private fun writeAtomic(target: File, text: String) {
        val tmp = File(target.parentFile, "${target.name}.tmp")
        tmp.writeText(text)
        if (!tmp.renameTo(target)) {
            target.writeText(text)
            tmp.delete()
        }
    }
}
