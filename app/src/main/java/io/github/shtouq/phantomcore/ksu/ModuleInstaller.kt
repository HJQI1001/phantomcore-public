package io.github.shtouq.phantomcore.ksu

import android.content.Context
import android.system.Os
import android.util.Log
import io.github.shtouq.phantomcore.CtlClient
import org.json.JSONArray
import org.json.JSONObject
import java.io.File
import java.io.FileInputStream
import java.io.FileOutputStream
import java.util.zip.ZipFile

/**
 * ModuleInstaller —— Magisk / KernelSU 标准模块 .zip 防炸弹安装、启停、卸载与 Overlay 层同步。
 * 所有校验均基于真实解压字节数与规范化路径，任一失败立即清空 staging 目录，保证零残留。
 */
object ModuleInstaller {
    private const val TAG = "PC_MOD"
    const val MAX_ENTRIES = 4096 /* PC_ALLOW:模块 ZIP 条目上限，与页大小无关 */
    const val MAX_SINGLE_FILE_BYTES = 64L * 1024L * 1024L
    const val MAX_TOTAL_BYTES = 512L * 1024L * 1024L
    const val MAX_RATIO = 50L
    private const val RATIO_MIN_BYTES = 65536L

    private val ID_REGEX = Regex("^[A-Za-z0-9][A-Za-z0-9._-]{0,63}$")
    private val OVERLAY_PREFIXES = listOf("system/", "vendor/", "product/", "system_ext/", "odm/")
    private val ALLOW_META_FILES = setOf(
        "module.prop", "post-fs-data.sh", "service.sh", "zygisk/arm64-v8a.so"
    )

    data class ModuleInfo(
        val id: String,
        val name: String,
        val version: String,
        val versionCode: Int,
        val author: String,
        val enabled: Boolean,
        val hasZygisk: Boolean,
        val hasOverlay: Boolean
    )

    data class InstallResult(
        val ok: Boolean,
        val moduleId: String,
        val message: String
    )

    private fun modulesRoot(ctx: Context): File = File(ctx.filesDir, "modules")
    private fun overlayCfgFile(ctx: Context): File = File(ctx.filesDir, "run/overlay.cfg")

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

    private fun normalizeEntryName(raw: String): String? {
        if (raw.isEmpty() || raw.contains('\u0000') || raw.contains('\\')) return null
        if (raw.startsWith("/")) return null
        if (raw.length >= 2 && raw[1] == ':' && raw[0].isLetter()) return null
        val cleaned = raw.trimEnd('/')
        if (cleaned.isEmpty()) return ""
        val out = mutableListOf<String>()
        for (seg in cleaned.split('/')) {
            if (seg.isEmpty() || seg == ".") continue
            if (seg == "..") return null
            out.add(seg)
        }
        return out.joinToString("/")
    }

    private fun hasControlChar(s: String): Boolean =
        s.any { it.code < 0x20 || it.code == 0x7F }

    private fun parseAndValidateProp(propFile: File): ModuleInfo? {
        if (!propFile.isFile || propFile.length() > 65536L) return null
        val map = mutableMapOf<String, String>()
        propFile.readLines(Charsets.UTF_8).forEach { raw ->
            val line = raw.trim()
            if (line.isEmpty() || line.startsWith("#")) return@forEach
            val eq = line.indexOf('=')
            if (eq <= 0) return@forEach
            val k = line.substring(0, eq).trim()
            val v = line.substring(eq + 1).trim()
            map[k] = v
        }
        val id = map["id"] ?: return null
        val name = map["name"] ?: return null
        val version = map["version"] ?: return null
        val vcodeRaw = map["versionCode"] ?: return null
        val author = map["author"] ?: return null
        if (!ID_REGEX.matches(id)) return null
        val vcode = vcodeRaw.toIntOrNull() ?: return null
        if (vcode < 0) return null
        if (name.isEmpty() || version.isEmpty() || author.isEmpty()) return null
        if (hasControlChar(name) || hasControlChar(version) || hasControlChar(author)) return null
        return ModuleInfo(id, name, version, vcode, author, enabled = true, hasZygisk = false, hasOverlay = false)
    }

    private fun isValidElf64Arm64(f: File): Boolean {
        if (!f.isFile || f.length() < 64L) return false
        val hdr = ByteArray(64)
        FileInputStream(f).use { ins ->
            if (ins.read(hdr) != 64) return false
        }
        if (hdr[0] != 0x7F.toByte() || hdr[1] != 'E'.code.toByte() ||
            hdr[2] != 'L'.code.toByte() || hdr[3] != 'F'.code.toByte()) return false
        if (hdr[4] != 2.toByte() || hdr[5] != 1.toByte()) return false
        val mach = (hdr[18].toInt() and 0xFF) or ((hdr[19].toInt() and 0xFF) shl 8)
        return mach == 183
    }

    private fun saveMeta(modDir: File, info: ModuleInfo) {
        val obj = JSONObject()
            .put("id", info.id)
            .put("name", info.name)
            .put("version", info.version)
            .put("versionCode", info.versionCode)
            .put("author", info.author)
            .put("enabled", info.enabled)
            .put("hasZygisk", info.hasZygisk)
            .put("hasOverlay", info.hasOverlay)
        writeAtomic(File(modDir, "meta.json"), obj.toString())
    }

    /** 安装模块 .zip（防 Zip Slip、防重复项、条目/单文件/总解压字节/压缩比校验，失败必清残留） */
    @Synchronized
    fun install(ctx: Context, zipFile: File): InstallResult {
        if (!zipFile.isFile) return InstallResult(false, "", "zip file missing")
        val root = modulesRoot(ctx)
        root.mkdirs()
        val stage = File(root, ".stage-${System.nanoTime()}")
        var committed = false
        try {
            stage.mkdirs()
            val stageCanon = stage.canonicalPath + File.separator
            val seen = mutableSetOf<String>()
            val zipSize = zipFile.length().coerceAtLeast(1L)
            var entries = 0
            var totalActual = 0L
            val buf = ByteArray(16384)

            ZipFile(zipFile).use { zf ->
                val en = zf.entries()
                while (en.hasMoreElements()) {
                    val entry = en.nextElement()
                    entries++
                    if (entries > MAX_ENTRIES) {
                        return InstallResult(false, "", "too many zip entries (>$MAX_ENTRIES)")
                    }
                    val norm = normalizeEntryName(entry.name)
                        ?: return InstallResult(false, "", "unsafe zip entry path: ${entry.name}")
                    if (norm.isEmpty() || entry.isDirectory) continue
                    if (!seen.add(norm)) {
                        return InstallResult(false, "", "duplicate zip entry: $norm")
                    }

                    val targetRel = when {
                        norm in ALLOW_META_FILES -> norm
                        OVERLAY_PREFIXES.any { norm.startsWith(it) } -> "overlay/$norm"
                        else -> null
                    }
                    val outFile = targetRel?.let { File(stage, it) }
                    if (outFile != null) {
                        outFile.parentFile?.mkdirs()
                        if (!outFile.canonicalPath.startsWith(stageCanon)) {
                            return InstallResult(false, "", "zip entry escapes staging dir: $norm")
                        }
                    }

                    var entryActual = 0L
                    val compSize = entry.compressedSize
                    zf.getInputStream(entry).use { ins ->
                        val fos = outFile?.let { FileOutputStream(it) }
                        try {
                            while (true) {
                                val r = ins.read(buf)
                                if (r <= 0) break
                                entryActual += r
                                totalActual += r
                                if (entryActual > MAX_SINGLE_FILE_BYTES) {
                                    return InstallResult(false, "", "single file exceeds 64 MiB: $norm")
                                }
                                if (totalActual > MAX_TOTAL_BYTES) {
                                    return InstallResult(false, "", "total extracted bytes exceed 512 MiB")
                                }
                                if (compSize > 0L && entryActual > RATIO_MIN_BYTES && entryActual > compSize * MAX_RATIO) {
                                    return InstallResult(false, "", "entry compression ratio exceeds ${MAX_RATIO}x: $norm")
                                }
                                if (totalActual > RATIO_MIN_BYTES && totalActual > zipSize * MAX_RATIO) {
                                    return InstallResult(false, "", "total compression ratio exceeds ${MAX_RATIO}x")
                                }
                                fos?.write(buf, 0, r)
                            }
                        } finally {
                            fos?.close()
                        }
                    }
                    if (outFile != null && (norm.endsWith(".sh") || norm.startsWith("system/bin/") || norm.startsWith("vendor/bin/"))) {
                        outFile.setExecutable(true, false)
                    }
                }
            }

            val parsed = parseAndValidateProp(File(stage, "module.prop"))
                ?: return InstallResult(false, "", "invalid or missing module.prop")
            val zygFile = File(stage, "zygisk/arm64-v8a.so")
            val hasZygisk = zygFile.isFile
            if (hasZygisk && !isValidElf64Arm64(zygFile)) {
                return InstallResult(false, "", "invalid ELF64 arm64 zygisk library")
            }
            val hasOverlay = File(stage, "overlay").isDirectory
            val info = parsed.copy(enabled = true, hasZygisk = hasZygisk, hasOverlay = hasOverlay)
            saveMeta(stage, info)

            val dest = File(root, info.id)
            val backup = File(root, ".bak-${info.id}-${System.nanoTime()}")
            if (dest.exists() && !dest.renameTo(backup)) {
                return InstallResult(false, "", "failed to rotate existing module")
            }
            if (!stage.renameTo(dest)) {
                if (backup.exists()) backup.renameTo(dest)
                return InstallResult(false, "", "failed to commit module dir")
            }
            committed = true
            if (backup.exists()) backup.deleteRecursively()
            syncOverlayModules(ctx)
            return InstallResult(true, info.id, "installed ${info.id} (${info.version})")
        } catch (t: Throwable) {
            return InstallResult(false, "", "install rejected: ${t.message ?: t.javaClass.simpleName}")
        } finally {
            if (!committed && stage.exists()) {
                stage.deleteRecursively()
            }
        }
    }

    fun listModules(ctx: Context): List<ModuleInfo> {
        val root = modulesRoot(ctx)
        if (!root.isDirectory) return emptyList()
        return root.listFiles()
            ?.filter { it.isDirectory && !it.name.startsWith(".") }
            ?.sortedBy { it.name }
            ?.mapNotNull { dir ->
                val mf = File(dir, "meta.json")
                if (!mf.isFile) return@mapNotNull null
                try {
                    val o = JSONObject(mf.readText(Charsets.UTF_8))
                    ModuleInfo(
                        id = o.getString("id"),
                        name = o.getString("name"),
                        version = o.getString("version"),
                        versionCode = o.getInt("versionCode"),
                        author = o.getString("author"),
                        enabled = o.optBoolean("enabled", true),
                        hasZygisk = o.optBoolean("hasZygisk", false),
                        hasOverlay = o.optBoolean("hasOverlay", false)
                    )
                } catch (_: Throwable) {
                    null
                }
            } ?: emptyList()
    }

    @Synchronized
    fun setEnabled(ctx: Context, id: String, enabled: Boolean): Boolean {
        if (!ID_REGEX.matches(id)) return false
        val info = listModules(ctx).firstOrNull { it.id == id } ?: return false
        val dir = File(modulesRoot(ctx), id)
        return try {
            saveMeta(dir, info.copy(enabled = enabled))
            syncOverlayModules(ctx)
            true
        } catch (_: Throwable) {
            false
        }
    }

    @Synchronized
    fun uninstall(ctx: Context, id: String): Boolean {
        if (!ID_REGEX.matches(id)) return false
        val dir = File(modulesRoot(ctx), id)
        if (!dir.isDirectory) return false
        val ok = dir.deleteRecursively()
        if (ok) syncOverlayModules(ctx)
        return ok
    }

    /** 同步已启用模块的 overlay 层到 files/run/overlay.cfg，保留 upper=/bind=/umount_uid= 行 */
    @Synchronized
    fun syncOverlayModules(ctx: Context) {
        val cfg = overlayCfgFile(ctx)
        val kept = mutableListOf<String>()
        if (cfg.isFile) {
            try {
                cfg.readLines(Charsets.UTF_8).forEach { raw ->
                    val t = raw.trim()
                    if (t.isNotEmpty() && !t.startsWith("module=")) {
                        kept.add(t)
                    }
                }
            } catch (_: Throwable) {
            }
        }
        val mods = listModules(ctx)
            .filter { it.enabled && it.hasOverlay }
            .sortedBy { it.id }
            .mapNotNull { info ->
                val d = File(modulesRoot(ctx), "${info.id}/overlay")
                if (d.isDirectory) "module=${d.absolutePath}" else null
            }
        // 非安全模式下，将 PhoneInjection 封存 Whiteout 层置于最高优先级
        val sealLines = if (!io.github.shtouq.phantomcore.SafeMode.isEnabled(ctx)) {
            io.github.shtouq.phantomcore.PhoneInjectionAnalyzer.activeSealOverlayDir(ctx)
                ?.let { listOf("module=${it.absolutePath}") } ?: emptyList()
        } else {
            emptyList()
        }
        val allMods = sealLines + mods
        if (allMods.isEmpty() && kept.isEmpty() && !cfg.exists()) return
        val out = (allMods + kept).joinToString("\n") + "\n"
        if (out.toByteArray(Charsets.UTF_8).size >= 32768) {
            Log.e(TAG, "overlay.cfg exceeds 32 KiB limit; refusing silent truncation")
            return
        }
        try {
            writeAtomic(cfg, out)
            CtlClient.call(ctx.filesDir.absolutePath, CtlClient.CMD_OVL_RELOAD)
        } catch (_: Throwable) {
        }
    }

    fun listModulesJson(ctx: Context): String {
        val arr = JSONArray()
        for (m in listModules(ctx)) {
            arr.put(
                JSONObject()
                    .put("id", m.id)
                    .put("name", m.name)
                    .put("version", m.version)
                    .put("versionCode", m.versionCode)
                    .put("author", m.author)
                    .put("enabled", m.enabled)
                    .put("hasZygisk", m.hasZygisk)
                    .put("hasOverlay", m.hasOverlay)
            )
        }
        return arr.toString()
    }
}
