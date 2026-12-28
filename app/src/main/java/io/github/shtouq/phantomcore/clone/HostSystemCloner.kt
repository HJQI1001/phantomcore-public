package io.github.shtouq.phantomcore.clone

import android.content.Context
import android.system.ErrnoException
import android.system.Os
import android.system.OsConstants
import io.github.shtouq.phantomcore.SafeMode
import org.json.JSONArray
import org.json.JSONObject
import java.io.File
import java.io.FileInputStream
import java.io.FileOutputStream
import java.io.RandomAccessFile
import java.nio.file.Files
import java.nio.file.StandardCopyOption
import java.security.MessageDigest

/**
 * HostSystemCloner —— 免 Root 只读体检本机系统分区并执行 DT_NEEDED 依赖闭包与页对齐门禁。
 * 严格运行在当前 untrusted_app 权限下，绝不尝试提权或绕过宿主 SELinux；
 * 存在任何必需可执行文件拒读、缺失、非法 ELF、依赖缺口或页对齐不达标时，
 * 一律返回 CLONE_INCOMPLETE 并明确拒绝组装只读镜像，同时提示改用官方 GSI 导入。
 */
object HostSystemCloner {
    const val STATUS_READY = "CLONE_READY"
    const val STATUS_ASSEMBLED = "CLONE_ASSEMBLED"
    const val STATUS_INCOMPLETE = "CLONE_INCOMPLETE"
    const val EXIT_READY = 0
    const val EXIT_INCOMPLETE = 2

    private const val ELFCLASS64 = 2
    private const val ELFDATA2LSB = 1
    private const val ET_EXEC = 2
    private const val ET_DYN = 3
    private const val EM_AARCH64 = 183
    private const val PT_LOAD = 1
    private const val PT_DYNAMIC = 2
    private const val PT_INTERP = 3
    private const val PF_X = 1
    private const val PF_W = 2
    private const val PF_R = 4
    private const val DT_NULL = 0L
    private const val DT_NEEDED = 1L
    private const val DT_STRTAB = 5L
    private const val DT_STRSZ = 10L

    private const val PAGE_16K = 16384L
    private const val MAX_PHDRS = 128
    private const val MAX_DYN_ENTS = 2048
    private const val MAX_STRTAB_BYTES = 1024L * 1024L
    private const val MAX_SYMLINK_HOPS = 10
    private const val MAX_LIST_CAP = 120
    private const val MAX_PART_ENUM = 400
    private const val MAX_CLOSURE_FILES = 1024

    private val PARTITIONS = listOf("/system", "/system_ext", "/product", "/vendor")
    private val SUBDIRS = listOf("bin", "lib64", "etc")

    private val REQUIRED_BINS = listOf(
        "/system/bin/sh",
        "/system/bin/toybox",
        "/system/bin/toolbox",
        "/system/bin/servicemanager",
        "/system/bin/service",
        "/system/bin/dumpsys",
        "/system/bin/cmd",
        "/system/bin/logd",
        "/system/bin/getprop",
        "/system/bin/id",
        "/system/bin/ps"
    )
    private val LINKER_CANDIDATES = listOf(
        "/apex/com.android.runtime/bin/linker64",
        "/system/bin/linker64",
        "/system/bin/bootstrap/linker64"
    )
    private val OPTIONAL_SEEDS = listOf(
        "/apex/com.android.runtime/bin/linkerconfig",
        "/system/lib64/libbinder_ndk.so"
    )
    private val LIB_DIRS = listOf(
        "/system/lib64",
        "/apex/com.android.runtime/lib64/bionic",
        "/apex/com.android.runtime/lib64",
        "/apex/com.android.i18n/lib64",
        "/apex/com.android.art/lib64",
        "/system_ext/lib64",
        "/product/lib64",
        "/vendor/lib64"
    )

    private data class Phdr(
        val type: Int,
        val flags: Int,
        val offset: Long,
        val vaddr: Long,
        val filesz: Long,
        val memsz: Long,
        val align: Long
    )

    private data class ElfInfo(
        val ok: Boolean,
        val error: String = "",
        val alignHostOk: Boolean = false,
        val align16kOk: Boolean = false,
        val minLoadAlign: Long = 0L,
        val interp: String = "",
        val needed: List<String> = emptyList()
    )

    data class CloneResult(
        val ok: Boolean,
        val status: String,
        val exitCode: Int,
        val reportPath: String,
        val assembledDir: String = "",
        val summary: String = "",
        val report: JSONObject
    )

    private fun cloneBaseDir(ctx: Context, instanceId: String): File =
        File(SafeMode.instanceDir(ctx, instanceId), "clone")

    private fun reportFile(ctx: Context, instanceId: String): File =
        File(cloneBaseDir(ctx, instanceId), "clone_report.json")

    private fun assembledRootDir(ctx: Context, instanceId: String): File =
        File(cloneBaseDir(ctx, instanceId), "rootfs_ro")

    private fun hostPageSize(): Long = try {
        Os.sysconf(OsConstants._SC_PAGESIZE).takeIf { it > 0L } ?: PAGE_16K
    } catch (_: Throwable) {
        PAGE_16K
    }

    private fun u16(b: ByteArray, off: Int): Int =
        (b[off].toInt() and 0xFF) or ((b[off + 1].toInt() and 0xFF) shl 8)

    private fun u32(b: ByteArray, off: Int): Int =
        (b[off].toInt() and 0xFF) or
            ((b[off + 1].toInt() and 0xFF) shl 8) or
            ((b[off + 2].toInt() and 0xFF) shl 16) or
            ((b[off + 3].toInt() and 0xFF) shl 24)

    private fun u64(b: ByteArray, off: Int): Long =
        (u32(b, off).toLong() and 0xFFFFFFFFL) or
            ((u32(b, off + 4).toLong() and 0xFFFFFFFFL) shl 32)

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

    private fun normalizeGuestPath(path: String): String {
        val parts = mutableListOf<String>()
        for (seg in path.split('/')) {
            when (seg) {
                "", "." -> continue
                ".." -> if (parts.isNotEmpty()) parts.removeAt(parts.size - 1)
                else -> parts.add(seg)
            }
        }
        return "/" + parts.joinToString("/")
    }

    /** 在指定根目录内解析相对/绝对符号链接；非 "/" 根目录严禁越界逃逸 */
    private fun resolveGuestFile(root: File, rawGuestPath: String): Triple<File?, String, String> {
        val isSysRoot = root.path == "/"
        val rootCanon = if (isSysRoot) "/" else root.canonicalPath
        var cur = normalizeGuestPath(rawGuestPath)
        for (hop in 0 until MAX_SYMLINK_HOPS) {
            val f = if (isSysRoot) File(cur) else File(root, cur.removePrefix("/"))
            val st = try {
                Os.lstat(f.path)
            } catch (e: ErrnoException) {
                val cls = when (e.errno) {
                    OsConstants.EACCES, OsConstants.EPERM -> "EACCES"
                    OsConstants.ENOENT, OsConstants.ENOTDIR -> "ENOENT"
                    else -> "ERRNO_${e.errno}"
                }
                return Triple(null, cur, cls)
            } catch (_: Throwable) {
                return Triple(null, cur, "ERR")
            }
            if (!OsConstants.S_ISLNK(st.st_mode)) {
                if (!OsConstants.S_ISREG(st.st_mode)) return Triple(null, cur, "NOT_REG")
                if (!isSysRoot) {
                    val fc = try { f.canonicalPath } catch (_: Throwable) { return Triple(null, cur, "ESCAPE") }
                    if (fc != rootCanon && !fc.startsWith(rootCanon + File.separator)) {
                        return Triple(null, cur, "ESCAPE")
                    }
                }
                return Triple(f, cur, "OK")
            }
            val target = try {
                Os.readlink(f.path)
            } catch (e: ErrnoException) {
                val cls = if (e.errno == OsConstants.EACCES || e.errno == OsConstants.EPERM) "EACCES" else "SYMLINK_ERR"
                return Triple(null, cur, cls)
            }
            cur = if (target.startsWith("/")) {
                normalizeGuestPath(target)
            } else {
                val slash = cur.lastIndexOf('/')
                val parent = if (slash <= 0) "/" else cur.substring(0, slash)
                normalizeGuestPath("$parent/$target")
            }
        }
        return Triple(null, cur, "ELOOP")
    }

    /** 校验 PT_LOAD 表对齐与权限隔离（严格模式：p_align >= ps 且异权段不同页） */
    private fun checkPhdrs(phdrs: List<Phdr>, ps: Long): Pair<Boolean, Long> {
        if (ps <= 0L || (ps and (ps - 1L)) != 0L) return Pair(false, 0L)
        val loads = phdrs.filter { it.type == PT_LOAD }
        if (loads.isEmpty()) return Pair(false, 0L)
        var minAl = Long.MAX_VALUE
        for (p in loads) {
            if (p.vaddr < 0L || p.memsz < 0L || p.filesz < 0L || p.offset < 0L || p.align < 0L) {
                return Pair(false, 0L)
            }
            if (p.memsz > Long.MAX_VALUE - p.vaddr || p.vaddr + p.memsz > Long.MAX_VALUE - (ps - 1L)) {
                return Pair(false, 0L)
            }
            val al = if (p.align == 0L) 1L else p.align
            if ((al and (al - 1L)) != 0L || al > (2L shl 20)) return Pair(false, 0L)
            if (al < minAl) minAl = al
            if (al < ps) return Pair(false, minAl)
            if (((p.vaddr - p.offset) and (ps - 1L)) != 0L) return Pair(false, minAl)
            if ((p.flags and PF_W) != 0 && (p.flags and PF_X) != 0) return Pair(false, minAl)
        }
        val mask = (ps - 1L).inv()
        for (i in loads.indices) {
            val a = loads[i]
            val si = a.vaddr and mask
            val ei = (a.vaddr + a.memsz + ps - 1L) and mask
            val fi = a.flags and (PF_R or PF_W or PF_X)
            for (j in i + 1 until loads.size) {
                val b = loads[j]
                val sj = b.vaddr and mask
                val ej = (b.vaddr + b.memsz + ps - 1L) and mask
                if (sj < ei && si < ej) {
                    val fj = b.flags and (PF_R or PF_W or PF_X)
                    if (fi != fj) return Pair(false, minAl)
                }
            }
        }
        return Pair(true, if (minAl == Long.MAX_VALUE) 0L else minAl)
    }

    private fun vaddrToOff(phdrs: List<Phdr>, vaddr: Long): Long? {
        for (p in phdrs) {
            if (p.type != PT_LOAD) continue
            if (vaddr >= p.vaddr) {
                val delta = vaddr - p.vaddr
                if (delta < p.filesz) return p.offset + delta
            }
        }
        return null
    }

    /** 只读解析单个 ELF64 文件：提取 PT_LOAD 对齐、PT_INTERP 与 DT_NEEDED */
    private fun inspectElf(file: File, hostPs: Long): ElfInfo {
        return try {
            RandomAccessFile(file, "r").use { raf ->
                val fLen = raf.length()
                if (fLen < 64L) return ElfInfo(false, "truncated_header")
                val eh = ByteArray(64)
                raf.readFully(eh)
                if (eh[0] != 0x7F.toByte() || eh[1] != 'E'.code.toByte() ||
                    eh[2] != 'L'.code.toByte() || eh[3] != 'F'.code.toByte()
                ) return ElfInfo(false, "not_elf")
                if ((eh[4].toInt() and 0xFF) != ELFCLASS64 || (eh[5].toInt() and 0xFF) != ELFDATA2LSB) {
                    return ElfInfo(false, "not_elf64_le")
                }
                val eType = u16(eh, 16)
                val eMach = u16(eh, 18)
                if (eMach != EM_AARCH64) return ElfInfo(false, "not_aarch64")
                if (eType != ET_EXEC && eType != ET_DYN) return ElfInfo(false, "unsupported_type")
                val ePhoff = u64(eh, 32)
                val ePhent = u16(eh, 54)
                val ePhnum = u16(eh, 56)
                if (ePhent < 56 || ePhnum <= 0 || ePhnum > MAX_PHDRS) return ElfInfo(false, "bad_phdrs")
                val phBytes = ePhent.toLong() * ePhnum.toLong()
                if (ePhoff < 0L || ePhoff > fLen || phBytes > fLen - ePhoff) return ElfInfo(false, "oob_phdrs")

                val phRaw = ByteArray(phBytes.toInt())
                raf.seek(ePhoff)
                raf.readFully(phRaw)
                val phdrs = ArrayList<Phdr>(ePhnum)
                var dynOff = -1L
                var dynSz = 0L
                var interp = ""
                for (i in 0 until ePhnum) {
                    val o = i * ePhent
                    val p = Phdr(
                        type = u32(phRaw, o),
                        flags = u32(phRaw, o + 4),
                        offset = u64(phRaw, o + 8),
                        vaddr = u64(phRaw, o + 16),
                        filesz = u64(phRaw, o + 32),
                        memsz = u64(phRaw, o + 40),
                        align = u64(phRaw, o + 48)
                    )
                    phdrs.add(p)
                    if (p.type == PT_DYNAMIC && p.offset >= 0L && p.filesz >= 0L && p.offset <= fLen && p.filesz <= fLen - p.offset) {
                        dynOff = p.offset
                        dynSz = p.filesz
                    } else if (p.type == PT_INTERP && interp.isEmpty() && p.filesz in 2L..256L &&
                        p.offset >= 0L && p.offset <= fLen && p.filesz <= fLen - p.offset
                    ) {
                        val ib = ByteArray(p.filesz.toInt())
                        raf.seek(p.offset)
                        raf.readFully(ib)
                        val end = ib.indexOf(0.toByte()).let { if (it < 0) ib.size else it }
                        interp = String(ib, 0, end, Charsets.UTF_8)
                    }
                }

                val (hostOk, minAl) = checkPhdrs(phdrs, hostPs)
                val (ok16k, _) = checkPhdrs(phdrs, PAGE_16K)
                if (dynOff < 0L || dynSz == 0L) {
                    return ElfInfo(true, "", hostOk, ok16k, minAl, interp, emptyList())
                }
                val entCnt = (dynSz / 16L).coerceAtMost(MAX_DYN_ENTS.toLong()).toInt()
                val dynBuf = ByteArray(entCnt * 16)
                raf.seek(dynOff)
                raf.readFully(dynBuf)
                var strVa = -1L
                var strSz = 0L
                val needOffs = mutableListOf<Long>()
                for (i in 0 until entCnt) {
                    val o = i * 16
                    val tag = u64(dynBuf, o)
                    val value = u64(dynBuf, o + 8)
                    if (tag == DT_NULL) break
                    when (tag) {
                        DT_STRTAB -> strVa = value
                        DT_STRSZ -> strSz = value
                        DT_NEEDED -> if (needOffs.size < 256) needOffs.add(value)
                    }
                }
                val needed = mutableListOf<String>()
                if (needOffs.isNotEmpty()) {
                    val strOff = if (strVa >= 0L) vaddrToOff(phdrs, strVa) else null
                    if (strOff == null || strSz <= 0L || strSz > MAX_STRTAB_BYTES || strOff > fLen || strSz > fLen - strOff) {
                        return ElfInfo(false, "bad_dyn_strtab", hostOk, ok16k, minAl, interp, emptyList())
                    }
                    val strBuf = ByteArray(strSz.toInt())
                    raf.seek(strOff)
                    raf.readFully(strBuf)
                    for (no in needOffs) {
                        if (no < 0L || no >= strSz) return ElfInfo(false, "oob_needed_off", hostOk, ok16k, minAl, interp, emptyList())
                        var e = no.toInt()
                        while (e < strBuf.size && strBuf[e] != 0.toByte()) e++
                        if (e >= strBuf.size || e == no.toInt()) return ElfInfo(false, "unterminated_needed", hostOk, ok16k, minAl, interp, emptyList())
                        needed.add(String(strBuf, no.toInt(), e - no.toInt(), Charsets.UTF_8))
                    }
                }
                ElfInfo(true, "", hostOk, ok16k, minAl, interp, needed)
            }
        } catch (e: SecurityException) {
            ElfInfo(false, "EACCES")
        } catch (e: java.io.IOException) {
            val msg = e.message ?: ""
            if (msg.contains("Permission denied", ignoreCase = true) || msg.contains("EACCES")) {
                ElfInfo(false, "EACCES")
            } else {
                ElfInfo(false, "io_error")
            }
        } catch (_: Throwable) {
            ElfInfo(false, "parse_error")
        }
    }

    private fun scanPartitionSummaries(root: File, readableOut: MutableList<String>, deniedOut: MutableList<String>): JSONArray {
        val isSysRoot = root.path == "/"
        val arr = JSONArray()
        for (part in PARTITIONS) {
            var rCnt = 0
            var dCnt = 0
            var mCnt = 0
            for (sub in SUBDIRS) {
                val rel = "$part/$sub"
                val dir = if (isSysRoot) File(rel) else File(root, rel.removePrefix("/"))
                val st = try {
                    Os.stat(dir.path)
                } catch (e: ErrnoException) {
                    if (e.errno == OsConstants.EACCES || e.errno == OsConstants.EPERM) {
                        dCnt++
                        if (deniedOut.size < MAX_LIST_CAP) deniedOut.add("$rel (EACCES)")
                    } else {
                        mCnt++
                    }
                    continue
                } catch (_: Throwable) {
                    mCnt++
                    continue
                }
                if (!OsConstants.S_ISDIR(st.st_mode)) continue
                val names = try {
                    dir.list()
                } catch (_: Throwable) {
                    null
                }
                if (names == null) {
                    dCnt++
                    if (deniedOut.size < MAX_LIST_CAP) deniedOut.add("$rel (dir_list_denied)")
                    continue
                }
                var inspected = 0
                for (name in names.sorted()) {
                    if (inspected >= MAX_PART_ENUM) break
                    inspected++
                    val itemRel = "$rel/$name"
                    val itemFile = File(dir, name)
                    try {
                        Os.access(itemFile.path, OsConstants.R_OK)
                        rCnt++
                        if (readableOut.size < MAX_LIST_CAP) readableOut.add(itemRel)
                    } catch (e: ErrnoException) {
                        if (e.errno == OsConstants.EACCES || e.errno == OsConstants.EPERM) {
                            dCnt++
                            if (deniedOut.size < MAX_LIST_CAP) deniedOut.add("$itemRel (EACCES)")
                        } else {
                            mCnt++
                        }
                    }
                }
            }
            arr.put(
                JSONObject()
                    .put("partition", part)
                    .put("readable", rCnt)
                    .put("denied", dCnt)
                    .put("missing", mCnt)
            )
        }
        return arr
    }

    /** 校验传入的扫描根目录（仅允许 "/" 或规范路径位于 filesDir 内部的子目录） */
    private fun validateScanRoot(ctx: Context, scanRoot: File): File? {
        if (scanRoot.path == "/") return File("/")
        val rootCanon = try { scanRoot.canonicalPath } catch (_: Throwable) { return null }
        val filesCanon = try { ctx.filesDir.canonicalPath } catch (_: Throwable) { return null }
        return if (rootCanon.startsWith(filesCanon + File.separator) && scanRoot.isDirectory) {
            File(rootCanon)
        } else null
    }

    /** 执行免 Root 只读体检：输出可读/SELinux 拒读清单、对齐表与 DT_NEEDED 闭包 */
    @Synchronized
    fun scan(
        ctx: Context,
        scanRoot: File = File("/"),
        instanceId: String = SafeMode.DEFAULT_INSTANCE
    ): CloneResult {
        if (!SafeMode.instanceIdValid(instanceId)) {
            val err = JSONObject().put("status", "ERROR").put("error", "invalid instanceId")
            return CloneResult(false, "ERROR", 1, "", "", "invalid instanceId", err)
        }
        val root = validateScanRoot(ctx, scanRoot)
            ?: return CloneResult(
                false, "ERROR", 1, "", "", "invalid scanRoot",
                JSONObject().put("status", "ERROR").put("error", "invalid scanRoot")
            )
        val ps = hostPageSize()
        val readableSample = mutableListOf<String>()
        val deniedEntries = mutableListOf<String>()
        val partArr = scanPartitionSummaries(root, readableSample, deniedEntries)

        val missingReq = mutableListOf<String>()
        val deniedReq = mutableListOf<String>()
        val missingNeeded = mutableListOf<String>()
        val alignHostFails = mutableListOf<String>()
        val align16kFails = mutableListOf<String>()
        val invalidElfs = mutableListOf<String>()
        val alignTable = JSONArray()
        val closureGuestPaths = mutableListOf<String>()

        val queue = ArrayDeque<String>()
        val visited = mutableSetOf<String>()
        for (b in REQUIRED_BINS) queue.add(b)
        // linker64 三选一，找到首个可读入口加入闭包；否则记缺失/拒读
        var linkerFound = false
        var linkerDenied = false
        for (lk in LINKER_CANDIDATES) {
            val (lf, _, lcls) = resolveGuestFile(root, lk)
            if (lf != null) {
                queue.add(lk)
                linkerFound = true
                break
            } else if (lcls == "EACCES") {
                linkerDenied = true
                deniedEntries.add("$lk (EACCES)")
            }
        }
        if (!linkerFound) {
            if (linkerDenied) deniedReq.add("linker64 (EACCES)")
            else missingReq.add("linker64")
        }
        for (opt in OPTIONAL_SEEDS) {
            val (of, _, _) = resolveGuestFile(root, opt)
            if (of != null) queue.add(opt)
        }

        val reqSet = REQUIRED_BINS.toSet()
        while (queue.isNotEmpty() && visited.size < MAX_CLOSURE_FILES) {
            val gpath = queue.removeFirst()
            val (rf, resolvedPath, cls) = resolveGuestFile(root, gpath)
            if (rf == null) {
                if (cls == "EACCES") {
                    if (gpath in reqSet || gpath in LINKER_CANDIDATES) deniedReq.add("$gpath (EACCES)")
                    if (deniedEntries.size < MAX_LIST_CAP) deniedEntries.add("$gpath (EACCES)")
                } else {
                    if (gpath in reqSet || gpath in LINKER_CANDIDATES) missingReq.add("$gpath ($cls)")
                }
                continue
            }
            if (!visited.add(resolvedPath)) continue
            closureGuestPaths.add(resolvedPath)
            val info = inspectElf(rf, ps)
            if (!info.ok) {
                if (info.error == "EACCES") {
                    if (gpath in reqSet || gpath in LINKER_CANDIDATES) deniedReq.add("$gpath (EACCES)")
                    if (deniedEntries.size < MAX_LIST_CAP) deniedEntries.add("$resolvedPath (EACCES)")
                } else if (info.error != "not_elf") {
                    invalidElfs.add("$resolvedPath (${info.error})")
                }
                continue
            }
            if (!info.alignHostOk) alignHostFails.add(resolvedPath)
            if (!info.align16kOk) align16kFails.add(resolvedPath)
            if (alignTable.length() < MAX_LIST_CAP) {
                alignTable.put(
                    JSONObject()
                        .put("path", resolvedPath)
                        .put("minLoadAlign", info.minLoadAlign)
                        .put("hostPageOk", info.alignHostOk)
                        .put("align16kOk", info.align16kOk)
                )
            }
            for (need in info.needed) {
                var foundLib = false
                var libDenied = false
                for (ldir in LIB_DIRS) {
                    val cand = "$ldir/$need"
                    val (lf, _, lcls) = resolveGuestFile(root, cand)
                    if (lf != null) {
                        queue.add(cand)
                        foundLib = true
                        break
                    } else if (lcls == "EACCES") {
                        libDenied = true
                    }
                }
                if (!foundLib) {
                    val tag = if (libDenied) "$need (EACCES)" else need
                    if (tag !in missingNeeded) missingNeeded.add(tag)
                }
            }
        }

        val ready = missingReq.isEmpty() && deniedReq.isEmpty() &&
            missingNeeded.isEmpty() && alignHostFails.isEmpty() && invalidElfs.isEmpty()
        val status = if (ready) STATUS_READY else STATUS_INCOMPLETE
        val exitCode = if (ready) EXIT_READY else EXIT_INCOMPLETE
        val summary = if (ready) {
            "闭包完整（${closureGuestPaths.size} 个 ELF），满足当前 ${ps}B 页对齐"
        } else {
            "拒绝组装：缺失入口 ${missingReq.size} / 拒读入口 ${deniedReq.size} / 缺依赖 ${missingNeeded.size} / 页对齐失败 ${alignHostFails.size} / 异常 ELF ${invalidElfs.size}，建议改用官方 GSI 导入"
        }

        val report = JSONObject()
            .put("schemaVersion", 1)
            .put("instanceId", instanceId)
            .put("scanRoot", if (root.path == "/") "/" else "<filesDir-sandbox>")
            .put("hostPageSize", ps)
            .put("status", status)
            .put("exitCode", exitCode)
            .put("elevationAttempted", false)
            .put("gsiImportRecommended", !ready)
            .put("summary", summary)
            .put("timestampMs", System.currentTimeMillis())
            .put("partitions", partArr)
            .put("closureFileCount", closureGuestPaths.size)
            .put("readableSample", JSONArray(readableSample))
            .put("deniedEntries", JSONArray(deniedEntries))
            .put("missingRequired", JSONArray(missingReq))
            .put("deniedRequired", JSONArray(deniedReq))
            .put("missingNeeded", JSONArray(missingNeeded))
            .put("alignHostFailures", JSONArray(alignHostFails))
            .put("align16kFailures", JSONArray(align16kFails))
            .put("invalidElfs", JSONArray(invalidElfs))
            .put("alignTable", alignTable)

        val rf = reportFile(ctx, instanceId)
        writeAtomic(rf, report.toString())
        return CloneResult(ready, status, exitCode, rf.absolutePath, "", summary, report)
    }

    /** 先执行完整只读体检；仅当 CLONE_READY 时才将完整闭包组装为只读实例 rootfs */
    @Synchronized
    fun assembleIfReady(
        ctx: Context,
        scanRoot: File = File("/"),
        instanceId: String = SafeMode.DEFAULT_INSTANCE
    ): CloneResult {
        val scanRes = scan(ctx, scanRoot, instanceId)
        if (scanRes.status != STATUS_READY) {
            return scanRes
        }
        val root = validateScanRoot(ctx, scanRoot) ?: return scanRes
        val ps = hostPageSize()
        val dest = assembledRootDir(ctx, instanceId)
        val stage = File(cloneBaseDir(ctx, instanceId), ".rootfs_ro_stage_${System.nanoTime()}")
        try {
            stage.mkdirs()
            val stageCanon = stage.canonicalPath + File.separator
            val queue = ArrayDeque<String>()
            val assembled = linkedSetOf<String>()
            for (b in REQUIRED_BINS) queue.add(b)
            for (lk in LINKER_CANDIDATES) {
                if (resolveGuestFile(root, lk).first != null) {
                    queue.add(lk)
                    break
                }
            }
            for (opt in OPTIONAL_SEEDS) {
                if (resolveGuestFile(root, opt).first != null) queue.add(opt)
            }
            val filesManifest = JSONArray()
            while (queue.isNotEmpty() && assembled.size < MAX_CLOSURE_FILES) {
                val gpath = queue.removeFirst()
                val (src, resolvedPath, _) = resolveGuestFile(root, gpath)
                if (src == null || !assembled.add(resolvedPath)) continue
                val info = inspectElf(src, ps)
                if (!info.ok && info.error != "not_elf") {
                    throw IllegalStateException("unexpected invalid elf during assembly: $resolvedPath")
                }
                val dstFile = File(stage, resolvedPath.removePrefix("/"))
                dstFile.parentFile?.mkdirs()
                if (!dstFile.canonicalPath.startsWith(stageCanon)) {
                    throw SecurityException("assembly path escapes stage dir")
                }
                FileInputStream(src).use { ins ->
                    FileOutputStream(dstFile).use { fos ->
                        ins.copyTo(fos)
                        fos.fd.sync()
                    }
                }
                val isBin = resolvedPath.contains("/bin/")
                try {
                    Os.chmod(dstFile.absolutePath, if (isBin) 0b101_101_101 else 0b100_100_100)
                } catch (_: Throwable) {}
                filesManifest.put(
                    JSONObject()
                        .put("path", resolvedPath)
                        .put("sizeBytes", dstFile.length())
                        .put("sha256", sha256File(dstFile))
                )
                for (need in info.needed) {
                    for (ldir in LIB_DIRS) {
                        val cand = "$ldir/$need"
                        if (resolveGuestFile(root, cand).first != null) {
                            queue.add(cand)
                            break
                        }
                    }
                }
            }
            writeAtomic(
                File(stage, "clone_manifest.json"),
                JSONObject()
                    .put("schemaVersion", 1)
                    .put("instanceId", instanceId)
                    .put("fileCount", filesManifest.length())
                    .put("files", filesManifest)
                    .toString()
            )
            if (dest.exists()) dest.deleteRecursively()
            if (!stage.renameTo(dest)) {
                throw IllegalStateException("failed to activate assembled rootfs")
            }
            val updated = scanRes.report
                .put("status", STATUS_ASSEMBLED)
                .put("exitCode", EXIT_READY)
                .put("assembledCount", filesManifest.length())
                .put("summary", "已组装只读 rootfs（${filesManifest.length()} 个文件）")
            writeAtomic(reportFile(ctx, instanceId), updated.toString())
            return CloneResult(
                true, STATUS_ASSEMBLED, EXIT_READY, reportFile(ctx, instanceId).absolutePath,
                dest.absolutePath, updated.optString("summary"), updated
            )
        } catch (t: Throwable) {
            if (stage.exists()) stage.deleteRecursively()
            val updated = scanRes.report
                .put("status", STATUS_INCOMPLETE)
                .put("exitCode", EXIT_INCOMPLETE)
                .put("summary", "组装中止：${t.message ?: t.javaClass.simpleName}")
            writeAtomic(reportFile(ctx, instanceId), updated.toString())
            return CloneResult(
                false, STATUS_INCOMPLETE, EXIT_INCOMPLETE, reportFile(ctx, instanceId).absolutePath,
                "", updated.optString("summary"), updated
            )
        }
    }

    /** 清理本地体检报告与已组装的临时只读镜像 */
    @Synchronized
    fun clear(ctx: Context, instanceId: String = SafeMode.DEFAULT_INSTANCE): Boolean {
        return try {
            val d = cloneBaseDir(ctx, instanceId)
            if (d.exists()) d.deleteRecursively()
            true
        } catch (_: Throwable) {
            false
        }
    }

    fun statusJson(ctx: Context, instanceId: String = SafeMode.DEFAULT_INSTANCE): String {
        val rf = reportFile(ctx, instanceId)
        if (!rf.isFile) {
            return JSONObject()
                .put("status", "NONE")
                .put("exitCode", EXIT_INCOMPLETE)
                .put("closureFileCount", 0)
                .put("missingNeededCount", 0)
                .put("deniedRequiredCount", 0)
                .put("gsiImportRecommended", true)
                .toString()
        }
        return try {
            rf.readText(Charsets.UTF_8)
        } catch (_: Throwable) {
            JSONObject().put("status", "ERROR").put("exitCode", 1).toString()
        }
    }
}
