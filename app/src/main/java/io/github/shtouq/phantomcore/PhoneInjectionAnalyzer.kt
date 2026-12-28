package io.github.shtouq.phantomcore

import android.content.Context
import android.system.Os
import io.github.shtouq.phantomcore.ksu.ModuleInstaller
import org.json.JSONArray
import org.json.JSONObject
import java.io.ByteArrayOutputStream
import java.io.File
import java.io.FileInputStream
import java.io.FileOutputStream
import java.nio.file.Files
import java.nio.file.StandardCopyOption
import java.security.MessageDigest
import java.util.zip.CRC32
import java.util.zip.ZipFile

/**
 * PhoneInjectionAnalyzer —— 定向分析含 telephony_injection.xml 与 android.uid.phone 的注入组件，
 * 实施 ZIP 预算、CRC32、resources.arsc 与二进制 AXML 防炸弹校验，
 * 生成 phone_injection_plan.json 并在独立 VFS Overlay 层经 Whiteout 可逆封存（绝不改写原始 APK 字节）。
 */
object PhoneInjectionAnalyzer {
    private const val MAX_ENTRIES = 4096 /* PC_ALLOW:APK ZIP 条目上限，与页大小无关 */
    private const val MAX_SINGLE_BYTES = 64L * 1024L * 1024L
    private const val MAX_TOTAL_BYTES = 256L * 1024L * 1024L
    private const val MAX_RATIO = 50L
    private const val RATIO_MIN_BYTES = 65536L
    private const val MAX_ARSC_BYTES = 32 * 1024 * 1024
    private const val MAX_ARSC_PACKAGES = 64
    private const val MAX_ARSC_STRINGS = 262144
    private const val MAX_ARSC_STYLES = 65536
    private const val MAX_ARSC_CHUNKS = 1024
    private const val MAX_AXML_BYTES = 8 * 1024 * 1024
    private const val MAX_AXML_CHUNKS = 4096 /* PC_ALLOW:AXML 块数量上限，与页大小无关 */
    private const val MAX_INJ_XML_BYTES = 1024 * 1024

    private const val RES_STRING_POOL_TYPE = 0x0001
    private const val RES_TABLE_TYPE = 0x0002
    private const val RES_XML_TYPE = 0x0003
    private const val RES_TABLE_PACKAGE_TYPE = 0x0200
    private const val RES_STRING_POOL_UTF8 = 0x0100

    private const val TOKEN_PHONE_UID = "android.uid.phone"
    private const val ENTRY_MANIFEST = "AndroidManifest.xml"
    private const val ENTRY_ARSC = "resources.arsc"
    private const val ENTRY_TELEPHONY_XML = "res/xml/telephony_injection.xml"
    private val ALLOWED_GUEST_PREFIXES = listOf(
        "/system/", "/system_ext/", "/product/", "/vendor/", "/odm/"
    )

    data class AnalysisResult(
        val ok: Boolean,
        val matched: Boolean,
        val reason: String,
        val sha256: String = "",
        val sizeBytes: Long = 0L,
        val hasArsc: Boolean = false,
        val manifestFormat: String = "",
        val guestPath: String = "",
        val sealPath: String = ""
    )

    private fun baseDir(ctx: Context, instanceId: String): File =
        File(SafeMode.instanceDir(ctx, instanceId), "phone_injection")

    private fun planFile(ctx: Context, instanceId: String): File =
        File(baseDir(ctx, instanceId), "phone_injection_plan.json")

    private fun sealDir(ctx: Context, instanceId: String): File =
        File(baseDir(ctx, instanceId), "overlay_seal")

    private fun readU16(b: ByteArray, off: Int): Int =
        (b[off].toInt() and 0xFF) or ((b[off + 1].toInt() and 0xFF) shl 8)

    private fun readU32(b: ByteArray, off: Int): Long =
        (b[off].toLong() and 0xFFL) or
            ((b[off + 1].toLong() and 0xFFL) shl 8) or
            ((b[off + 2].toLong() and 0xFFL) shl 16) or
            ((b[off + 3].toLong() and 0xFFL) shl 24)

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

    private fun sha256File(f: File): String {
        val md = MessageDigest.getInstance("SHA-256")
        val buf = ByteArray(16384)
        FileInputStream(f).use { ins ->
            while (true) {
                val r = ins.read(buf)
                if (r <= 0) break
                md.update(buf, 0, r)
            }
        }
        val d = md.digest()
        val sb = StringBuilder(d.size * 2)
        for (b in d) {
            val v = b.toInt() and 0xFF
            sb.append("0123456789abcdef"[v ushr 4])
            sb.append("0123456789abcdef"[v and 0x0F])
        }
        return sb.toString()
    }

    private fun normalizeZipEntry(raw: String): String? {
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

    private fun isGuestTargetValid(path: String): Boolean {
        if (path.length < 2 || path.length > 255 || !path.startsWith("/") || path.endsWith("/")) {
            return false
        }
        if (path.contains('\\')) return false
        for (ch in path) {
            if (ch.code < 0x21 || ch.code > 0x7E) return false
        }
        if (path.split('/').any { it == ".." }) return false
        return ALLOWED_GUEST_PREFIXES.any { path.startsWith(it) && path.length > it.length }
    }

    /** 校验 ResStringPool 头与索引/偏移边界 */
    private fun validateStringPool(data: ByteArray, off: Int, chdr: Int, csize: Long): Boolean {
        if (chdr < 28 || csize < chdr.toLong()) return false
        val strCnt = readU32(data, off + 8)
        val styCnt = readU32(data, off + 12)
        val strStart = readU32(data, off + 20)
        val styStart = readU32(data, off + 24)
        if (strCnt > MAX_ARSC_STRINGS.toLong() || styCnt > MAX_ARSC_STYLES.toLong()) return false
        val minData = chdr.toLong() + (strCnt + styCnt) * 4L
        if (minData > csize) return false
        if (strCnt > 0L && (strStart < minData || strStart >= csize)) return false
        if (styCnt > 0L && (styStart < minData || styStart > csize)) return false
        if (strCnt > 0L && styCnt > 0L && styStart < strStart) return false
        return true
    }

    /** 校验 resources.arsc 二进制结构与防炸弹预算 */
    private fun validateArsc(data: ByteArray): Boolean {
        if (data.size < 12 || data.size > MAX_ARSC_BYTES) return false
        val type = readU16(data, 0)
        val hdrSize = readU16(data, 2)
        val totalSize = readU32(data, 4)
        val pkgCnt = readU32(data, 8)
        if (type != RES_TABLE_TYPE || hdrSize < 12 || hdrSize.toLong() > totalSize) return false
        if (totalSize != data.size.toLong()) return false
        if (pkgCnt == 0L || pkgCnt > MAX_ARSC_PACKAGES.toLong()) return false

        var off = hdrSize.toLong()
        var chunks = 0
        var pkgSeen = 0L
        var sawPool = false
        while (off < totalSize) {
            if (chunks >= MAX_ARSC_CHUNKS) return false
            if (off + 8L > totalSize) return false
            val oi = off.toInt()
            val ctype = readU16(data, oi)
            val chdr = readU16(data, oi + 2)
            val csize = readU32(data, oi + 4)
            if (chdr < 8 || csize < chdr.toLong() || off + csize > totalSize) return false
            when (ctype) {
                RES_STRING_POOL_TYPE -> {
                    if (!validateStringPool(data, oi, chdr, csize)) return false
                    sawPool = true
                }
                RES_TABLE_PACKAGE_TYPE -> {
                    if (chdr < 284) return false
                    pkgSeen++
                    if (pkgSeen > MAX_ARSC_PACKAGES.toLong()) return false
                }
            }
            off += csize
            chunks++
        }
        return off == totalSize && sawPool && pkgSeen == pkgCnt
    }

    private fun matchUtf8PoolEntry(data: ByteArray, pos0: Int, limit: Int, tokenBytes: ByteArray): Int {
        var p = pos0
        if (p >= limit) return -1
        if ((data[p].toInt() and 0x80) != 0) {
            if (p + 2 > limit) return -1
            p += 2
        } else {
            p += 1
        }
        if (p >= limit) return -1
        val blen: Int
        if ((data[p].toInt() and 0x80) != 0) {
            if (p + 2 > limit) return -1
            blen = ((data[p].toInt() and 0x7F) shl 8) or (data[p + 1].toInt() and 0xFF)
            p += 2
        } else {
            blen = data[p].toInt() and 0xFF
            p += 1
        }
        if (p.toLong() + blen.toLong() > limit.toLong()) return -1
        if (blen != tokenBytes.size) return 0
        for (i in tokenBytes.indices) {
            if (data[p + i] != tokenBytes[i]) return 0
        }
        return 1
    }

    private fun matchUtf16PoolEntry(data: ByteArray, pos0: Int, limit: Int, token: String): Int {
        var p = pos0
        if (p.toLong() + 2L > limit.toLong()) return -1
        val u0 = readU16(data, p)
        val ulen: Long
        if ((u0 and 0x8000) != 0) {
            if (p.toLong() + 4L > limit.toLong()) return -1
            ulen = ((u0 and 0x7FFF).toLong() shl 16) or readU16(data, p + 2).toLong()
            p += 4
        } else {
            ulen = u0.toLong()
            p += 2
        }
        if (p.toLong() + ulen * 2L > limit.toLong()) return -1
        if (ulen != token.length.toLong()) return 0
        for (i in token.indices) {
            if (readU16(data, p + i * 2) != token[i].code) return 0
        }
        return 1
    }

    private fun isIdentChar(b: Byte): Boolean {
        val c = b.toInt() and 0xFF
        return (c in 'A'.code..'Z'.code) ||
            (c in 'a'.code..'z'.code) ||
            (c in '0'.code..'9'.code) ||
            c == '.'.code || c == '_'.code || c == '-'.code
    }

    /** 解析二进制 AXML（0x0003）或明文 XML 并精确匹配目标 token；返回 (format, hit) */
    private fun inspectManifest(data: ByteArray, token: String): Pair<String, Boolean>? {
        if (data.size < 4 || data.size > MAX_AXML_BYTES) return null
        val tokenBytes = token.toByteArray(Charsets.UTF_8)
        val magic = readU16(data, 0)
        if (magic != RES_XML_TYPE) {
            for (b in data) if (b == 0.toByte()) return null
            var start = 0
            if (data.size >= 3 &&
                (data[0].toInt() and 0xFF) == 0xEF &&
                (data[1].toInt() and 0xFF) == 0xBB &&
                (data[2].toInt() and 0xFF) == 0xBF
            ) {
                start = 3
            }
            while (start < data.size && (data[start] == ' '.code.toByte() ||
                    data[start] == '\t'.code.toByte() ||
                    data[start] == '\r'.code.toByte() ||
                    data[start] == '\n'.code.toByte())
            ) {
                start++
            }
            if (start >= data.size || data[start] != '<'.code.toByte()) return null
            var hit = false
            var i = start
            while (i + tokenBytes.size <= data.size) {
                var eq = true
                for (j in tokenBytes.indices) {
                    if (data[i + j] != tokenBytes[j]) {
                        eq = false
                        break
                    }
                }
                if (eq) {
                    val leftOk = (i == start) || !isIdentChar(data[i - 1])
                    val r = i + tokenBytes.size
                    val rightOk = (r == data.size) || !isIdentChar(data[r])
                    if (leftOk && rightOk) {
                        hit = true
                        break
                    }
                }
                i++
            }
            return Pair("xml", hit)
        }

        if (data.size < 8) return null
        val hdrSize = readU16(data, 2)
        val totalSize = readU32(data, 4)
        if (hdrSize < 8 || hdrSize.toLong() > totalSize || totalSize != data.size.toLong()) return null

        var off = hdrSize.toLong()
        var chunks = 0
        var sawPool = false
        var hit = false
        while (off < totalSize) {
            if (chunks >= MAX_AXML_CHUNKS) return null
            if (off + 8L > totalSize) return null
            val oi = off.toInt()
            val ctype = readU16(data, oi)
            val chdr = readU16(data, oi + 2)
            val csize = readU32(data, oi + 4)
            if (chdr < 8 || csize < chdr.toLong() || off + csize > totalSize) return null
            if (ctype == RES_STRING_POOL_TYPE) {
                if (!validateStringPool(data, oi, chdr, csize)) return null
                val strCnt = readU32(data, oi + 8).toInt()
                val styCnt = readU32(data, oi + 12)
                val flags = readU32(data, oi + 16)
                val strStart = readU32(data, oi + 20)
                val styStart = readU32(data, oi + 24)
                val strLimit = (oi.toLong() + if (styCnt > 0L && styStart > strStart) styStart else csize).toInt()
                val isUtf8 = (flags and RES_STRING_POOL_UTF8.toLong()) != 0L
                val poolAbsStart = oi + strStart.toInt()
                for (si in 0 until strCnt) {
                    val sOff = readU32(data, oi + chdr + si * 4)
                    val absPos = poolAbsStart.toLong() + sOff
                    if (absPos < poolAbsStart.toLong() || absPos >= strLimit.toLong()) return null
                    val mr = if (isUtf8) {
                        matchUtf8PoolEntry(data, absPos.toInt(), strLimit, tokenBytes)
                    } else {
                        matchUtf16PoolEntry(data, absPos.toInt(), strLimit, token)
                    }
                    if (mr < 0) return null
                    if (mr == 1) hit = true
                }
                sawPool = true
            }
            off += csize
            chunks++
        }
        if (off != totalSize || !sawPool) return null
        return Pair("axml", hit)
    }

    /** 只读分析候选 APK：执行 ZIP 预算、CRC32、resources.arsc 与 AXML 校验，绝不修改原文件 */
    fun analyzeApk(apkFile: File): AnalysisResult {
        if (!apkFile.isFile) return AnalysisResult(false, false, "apk file missing")
        val sizeBytes = apkFile.length()
        val zipSize = sizeBytes.coerceAtLeast(1L)
        val sha256 = sha256File(apkFile)

        var manifestBytes: ByteArray? = null
        var arscBytes: ByteArray? = null
        var hasTelephonyXml = false
        var telephonyXmlLen = 0

        try {
            ZipFile(apkFile).use { zf ->
                val seen = mutableSetOf<String>()
                val buf = ByteArray(16384)
                var entries = 0
                var totalActual = 0L
                val en = zf.entries()
                while (en.hasMoreElements()) {
                    val entry = en.nextElement()
                    entries++
                    if (entries > MAX_ENTRIES) {
                        return AnalysisResult(false, false, "too many zip entries (>$MAX_ENTRIES)", sha256, sizeBytes)
                    }
                    val norm = normalizeZipEntry(entry.name)
                        ?: return AnalysisResult(false, false, "unsafe zip entry path: ${entry.name}", sha256, sizeBytes)
                    if (norm.isEmpty() || entry.isDirectory) continue
                    if (!seen.add(norm)) {
                        return AnalysisResult(false, false, "duplicate zip entry: $norm", sha256, sizeBytes)
                    }

                    val captureCap = when (norm) {
                        ENTRY_MANIFEST -> MAX_AXML_BYTES
                        ENTRY_ARSC -> MAX_ARSC_BYTES
                        ENTRY_TELEPHONY_XML -> MAX_INJ_XML_BYTES
                        else -> 0
                    }
                    val capture = if (captureCap > 0) ByteArrayOutputStream() else null
                    val crc = CRC32()
                    var entryActual = 0L
                    val compSize = entry.compressedSize
                    zf.getInputStream(entry).use { ins ->
                        while (true) {
                            val r = ins.read(buf)
                            if (r <= 0) break
                            entryActual += r
                            totalActual += r
                            if (entryActual > MAX_SINGLE_BYTES) {
                                return AnalysisResult(false, false, "single entry exceeds 64 MiB: $norm", sha256, sizeBytes)
                            }
                            if (totalActual > MAX_TOTAL_BYTES) {
                                return AnalysisResult(false, false, "total extracted bytes exceed 256 MiB", sha256, sizeBytes)
                            }
                            if (compSize > 0L && entryActual > RATIO_MIN_BYTES && entryActual > compSize * MAX_RATIO) {
                                return AnalysisResult(false, false, "entry compression ratio exceeds ${MAX_RATIO}x: $norm", sha256, sizeBytes)
                            }
                            if (totalActual > RATIO_MIN_BYTES && totalActual > zipSize * MAX_RATIO) {
                                return AnalysisResult(false, false, "total compression ratio exceeds ${MAX_RATIO}x", sha256, sizeBytes)
                            }
                            if (capture != null) {
                                if (entryActual > captureCap.toLong()) {
                                    return AnalysisResult(false, false, "metadata entry exceeds budget: $norm", sha256, sizeBytes)
                                }
                                capture.write(buf, 0, r)
                            }
                            crc.update(buf, 0, r)
                        }
                    }
                    if (entry.crc >= 0L && crc.value != entry.crc) {
                        return AnalysisResult(false, false, "crc32 mismatch: $norm", sha256, sizeBytes)
                    }
                    when (norm) {
                        ENTRY_MANIFEST -> manifestBytes = capture?.toByteArray()
                        ENTRY_ARSC -> arscBytes = capture?.toByteArray()
                        ENTRY_TELEPHONY_XML -> {
                            hasTelephonyXml = true
                            telephonyXmlLen = capture?.size() ?: 0
                        }
                    }
                }
            }
        } catch (t: Throwable) {
            return AnalysisResult(false, false, "invalid zip: ${t.message ?: t.javaClass.simpleName}", sha256, sizeBytes)
        }

        val arsc = arscBytes
        val hasArsc = arsc != null
        if (arsc != null && !validateArsc(arsc)) {
            return AnalysisResult(false, false, "malformed or oversized resources.arsc", sha256, sizeBytes, hasArsc = true)
        }
        val manifest = manifestBytes
            ?: return AnalysisResult(false, false, "missing AndroidManifest.xml", sha256, sizeBytes, hasArsc = hasArsc)
        val manifestRes = inspectManifest(manifest, TOKEN_PHONE_UID)
            ?: return AnalysisResult(false, false, "malformed AndroidManifest.xml", sha256, sizeBytes, hasArsc = hasArsc)

        val matched = hasTelephonyXml && telephonyXmlLen > 0 && manifestRes.second
        val reason = if (matched) {
            "matched_telephony_injection_xml_and_android_uid_phone"
        } else {
            "no_injection_markers"
        }
        return AnalysisResult(
            ok = true,
            matched = matched,
            reason = reason,
            sha256 = sha256,
            sizeBytes = sizeBytes,
            hasArsc = hasArsc,
            manifestFormat = manifestRes.first
        )
    }

    private fun loadPlanObject(ctx: Context, instanceId: String): JSONObject {
        val f = planFile(ctx, instanceId)
        if (!f.isFile) {
            return JSONObject()
                .put("schemaVersion", 1)
                .put("instanceId", instanceId)
                .put("enabled", true)
                .put("updatedAtMs", System.currentTimeMillis())
                .put("entries", JSONArray())
        }
        return try {
            JSONObject(f.readText(Charsets.UTF_8))
        } catch (_: Throwable) {
            JSONObject()
                .put("schemaVersion", 1)
                .put("instanceId", instanceId)
                .put("enabled", true)
                .put("updatedAtMs", System.currentTimeMillis())
                .put("entries", JSONArray())
        }
    }

    private fun materializeWhiteouts(ctx: Context, instanceId: String, entries: JSONArray): String {
        val parent = baseDir(ctx, instanceId)
        parent.mkdirs()
        val finalDir = sealDir(ctx, instanceId)
        val stage = File(parent, ".overlay_seal_stage_${System.nanoTime()}")
        stage.mkdirs()
        val stageCanon = stage.canonicalPath + File.separator
        var lastSeal = ""
        try {
            for (i in 0 until entries.length()) {
                val gp = entries.getJSONObject(i).optString("guestPath", "")
                if (!isGuestTargetValid(gp)) continue
                val slash = gp.lastIndexOf('/')
                val relDir = gp.substring(1, slash)
                val name = gp.substring(slash + 1)
                val whFile = File(File(stage, relDir), ".wh.$name")
                whFile.parentFile?.mkdirs()
                if (!whFile.canonicalPath.startsWith(stageCanon)) {
                    throw SecurityException("whiteout path escapes seal dir")
                }
                FileOutputStream(whFile).use { it.fd.sync() }
                lastSeal = File(File(finalDir, relDir), ".wh.$name").absolutePath
            }
            if (finalDir.exists()) finalDir.deleteRecursively()
            if (!stage.renameTo(finalDir)) {
                throw IllegalStateException("failed to activate overlay_seal")
            }
        } catch (t: Throwable) {
            if (stage.exists()) stage.deleteRecursively()
            throw t
        }
        return lastSeal
    }

    /** 分析并写入封存计划；仅当合法且命中双特征时创建 Whiteout 标记并重载 Overlay */
    @Synchronized
    fun analyzeAndSeal(
        ctx: Context,
        apkFile: File,
        guestTargetPath: String,
        instanceId: String = SafeMode.DEFAULT_INSTANCE
    ): AnalysisResult {
        if (!SafeMode.instanceIdValid(instanceId)) {
            return AnalysisResult(false, false, "invalid instanceId")
        }
        if (!isGuestTargetValid(guestTargetPath)) {
            return AnalysisResult(false, false, "invalid guest target path")
        }
        val res = analyzeApk(apkFile)
        if (!res.ok || !res.matched) return res

        val plan = loadPlanObject(ctx, instanceId)
        val oldArr = plan.optJSONArray("entries") ?: JSONArray()
        val newArr = JSONArray()
        for (i in 0 until oldArr.length()) {
            val item = oldArr.optJSONObject(i) ?: continue
            if (item.optString("guestPath") != guestTargetPath) newArr.put(item)
        }
        newArr.put(
            JSONObject()
                .put("guestPath", guestTargetPath)
                .put("reason", res.reason)
                .put("sha256", res.sha256)
                .put("sizeBytes", res.sizeBytes)
                .put("hasArsc", res.hasArsc)
                .put("manifestFormat", res.manifestFormat)
        )
        plan.put("schemaVersion", 1)
            .put("instanceId", instanceId)
            .put("enabled", true)
            .put("updatedAtMs", System.currentTimeMillis())
            .put("entries", newArr)

        val sealPath = materializeWhiteouts(ctx, instanceId, newArr)
        writeAtomic(planFile(ctx, instanceId), plan.toString())
        ModuleInstaller.syncOverlayModules(ctx)
        return res.copy(guestPath = guestTargetPath, sealPath = sealPath)
    }

    /** 若封存启用且未处于安全模式，返回 VFS Whiteout 层目录；否则返回 null */
    fun activeSealOverlayDir(
        ctx: Context,
        instanceId: String = SafeMode.DEFAULT_INSTANCE
    ): File? {
        if (SafeMode.isEnabled(ctx, instanceId)) return null
        val pf = planFile(ctx, instanceId)
        if (!pf.isFile) return null
        return try {
            val plan = JSONObject(pf.readText(Charsets.UTF_8))
            val enabled = plan.optBoolean("enabled", false)
            val entries = plan.optJSONArray("entries") ?: JSONArray()
            val dir = sealDir(ctx, instanceId)
            if (enabled && entries.length() > 0 && dir.isDirectory) dir else null
        } catch (_: Throwable) {
            null
        }
    }

    /** 切换封存开关（安全模式下仍保持解除状态，退出安全模式后按计划生效） */
    @Synchronized
    fun setEnabled(
        ctx: Context,
        enabled: Boolean,
        instanceId: String = SafeMode.DEFAULT_INSTANCE
    ): Boolean {
        val pf = planFile(ctx, instanceId)
        if (!pf.isFile) return false
        return try {
            val plan = loadPlanObject(ctx, instanceId)
            plan.put("enabled", enabled).put("updatedAtMs", System.currentTimeMillis())
            writeAtomic(pf, plan.toString())
            ModuleInstaller.syncOverlayModules(ctx)
            true
        } catch (_: Throwable) {
            false
        }
    }

    /** 清空封存计划与 Whiteout 层目录，不触碰原始系统包文件 */
    @Synchronized
    fun clearPlan(ctx: Context, instanceId: String = SafeMode.DEFAULT_INSTANCE): Boolean {
        return try {
            val pf = planFile(ctx, instanceId)
            val sd = sealDir(ctx, instanceId)
            if (pf.exists()) pf.delete()
            if (sd.exists()) sd.deleteRecursively()
            ModuleInstaller.syncOverlayModules(ctx)
            true
        } catch (_: Throwable) {
            false
        }
    }

    fun statusJson(ctx: Context, instanceId: String = SafeMode.DEFAULT_INSTANCE): String {
        val safeSuppressed = SafeMode.isEnabled(ctx, instanceId)
        val pf = planFile(ctx, instanceId)
        if (!pf.isFile) {
            return JSONObject()
                .put("instanceId", instanceId)
                .put("enabled", false)
                .put("safeModeSuppressed", safeSuppressed)
                .put("active", false)
                .put("entryCount", 0)
                .put("entries", JSONArray())
                .toString()
        }
        val plan = loadPlanObject(ctx, instanceId)
        val enabled = plan.optBoolean("enabled", false)
        val entries = plan.optJSONArray("entries") ?: JSONArray()
        val active = enabled && !safeSuppressed && entries.length() > 0 && sealDir(ctx, instanceId).isDirectory
        return JSONObject()
            .put("instanceId", instanceId)
            .put("enabled", enabled)
            .put("safeModeSuppressed", safeSuppressed)
            .put("active", active)
            .put("entryCount", entries.length())
            .put("entries", entries)
            .toString()
    }
}
