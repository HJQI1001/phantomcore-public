package io.github.shtouq.phantomcore

import android.content.Context
import android.system.ErrnoException
import android.system.Os
import android.system.OsConstants
import android.util.Log
import java.io.File
import java.io.IOException
import java.security.MessageDigest

/**
 * RootfsInstaller —— 校验 files/guest/rootfs（对照 push_image.sh 推入的清单），
 * 并把 APK assets 内的 Guest 程序部署到 rootfs/data/local/tmp（可执行权限）。
 */
object RootfsInstaller {
    private const val TAG = "PC_ROOTFS"
    val GUEST_PROGRAMS = listOf(
        "guest_init", "pc_gfxdemo", "pc_testservice", "pc_bindertest",
        "t_exec", "t_exec_static", "t_syscall", "t_vpid", "pc_soak",
        "pc_codecd", "pc_codectest", "pc_audiotest", "pc_sensortest", "pc_inputtest", "pc_overlay_test", "pc_ksu_test",
        "pc_resetprop", "pc_vmount", "pc_zygisk_harness", "libpc_zygisk_sample.so", "pc_meta_test", "pc_sink_test", "pc_freeze_test", "pc_fusion_test", "pc_ime_test", "pc_bridge_test", "pc_proc_test", "pc_net_test",
        "libvulkan_gfxstream.so"
    )

    fun rootfsDir(ctx: Context) = File(ctx.filesDir, "guest/rootfs")

    private fun sha256(f: File): String {
        val md = MessageDigest.getInstance("SHA-256")
        f.inputStream().use { ins ->
            val buf = ByteArray(65536)
            while (true) {
                val n = ins.read(buf)
                if (n <= 0) break
                md.update(buf, 0, n)
            }
        }
        return md.digest().joinToString("") { "%02x".format(it) }
    }

    private const val STAMP_VERSION = "v1"

    private fun hex(b: ByteArray) = b.joinToString("") { "%02x".format(it) }

    /** 清单内全部文件的元数据指纹（大小/mtime/ctime/inode/mode）；任一文件缺失返回 null */
    private fun fingerprint(root: File, rels: List<String>): String? {
        val md = MessageDigest.getInstance("SHA-256")
        for (rel in rels) {
            val st = try {
                Os.stat(File(root, rel).path)
            } catch (e: ErrnoException) {
                return null
            }
            if (!OsConstants.S_ISREG(st.st_mode)) return null
            val line = "$rel|${st.st_size}|${st.st_mtim.tv_sec}.${st.st_mtim.tv_nsec}|" +
                "${st.st_ctim.tv_sec}.${st.st_ctim.tv_nsec}|${st.st_ino}|${st.st_mode}\n"
            md.update(line.toByteArray())
        }
        return hex(md.digest())
    }

    /**
     * 返回校验结果描述。清单不存在时只检查关键文件是否存在。
     * 首次（或清单、任一文件元数据变化时）全量 SHA-256，通过后写标记；之后只比对清单哈希与元数据。
     * 加锁避免界面与服务同时做全量校验。
     */
    @Synchronized
    fun verifyRootfs(ctx: Context): String {
        val root = rootfsDir(ctx)
        if (!File(root, "system/bin/sh").exists()) return "rootfs missing (run tools/push_image.sh)"
        val manifest = File(ctx.filesDir, "guest/rootfs.files.sha256")
        if (!manifest.exists()) return "rootfs present, manifest missing (not verified)"
        val entries = manifest.readLines().mapNotNull { line ->
            val sp = line.indexOf("  ")
            if (sp <= 0) null else line.substring(0, sp) to line.substring(sp + 2).removePrefix("./")
        }
        val rels = entries.map { it.second }
        val manifestHash = sha256(manifest)
        val stamp = File(ctx.filesDir, "guest/rootfs.verified.stamp")
        // 指纹在全量哈希之前采集：校验期间发生的改动下次会被发现
        val print = fingerprint(root, rels)
        val expected = print?.let { "$STAMP_VERSION\nmanifest=$manifestHash\ncount=${entries.size}\nfingerprint=$it\n" }
        val saved = try { stamp.readText() } catch (e: IOException) { null }
        if (expected != null && saved == expected) return "rootfs verified: ${entries.size} files"
        stamp.delete()
        var ok = 0
        var bad = 0
        for ((want, rel) in entries) {
            val f = File(root, rel)
            if (f.isFile && sha256(f) == want) ok++ else bad++
        }
        Log.i(TAG, "full sha256 verification: ok=$ok bad=$bad")
        if (bad == 0 && expected != null) {
            try { stamp.writeText(expected) } catch (e: IOException) { Log.w(TAG, "cannot write stamp: $e") }
        }
        return if (bad == 0) "rootfs verified: $ok files" else "rootfs mismatch: ok=$ok bad=$bad"
    }

    /** 部署 assets 里的 Guest 程序，返回部署数量 */
    fun deployGuestPrograms(ctx: Context): Int {
        val dst = File(rootfsDir(ctx), "data/local/tmp")
        dst.mkdirs()
        val assets = ctx.assets.list("")?.toSet() ?: emptySet()
        var n = 0
        for (name in GUEST_PROGRAMS) {
            if (name !in assets) {
                Log.w(TAG, "asset $name missing")
                continue
            }
            val out = File(dst, name)
            ctx.assets.open(name).use { ins -> out.outputStream().use { ins.copyTo(it) } }
            out.setReadable(true, false)
            out.setExecutable(true, false)
            n++
        }
        Log.i(TAG, "deployed $n guest programs to ${dst.absolutePath}")
        return n
    }
}
