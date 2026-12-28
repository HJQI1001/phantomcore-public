package io.github.shtouq.phantomcore.diag

import android.content.ContentProvider
import android.content.ContentValues
import android.content.Context
import android.database.Cursor
import android.database.MatrixCursor
import android.net.Uri
import android.os.ParcelFileDescriptor
import android.provider.OpenableColumns
import io.github.shtouq.phantomcore.R
import org.xmlpull.v1.XmlPullParser
import java.io.File
import java.io.FileNotFoundException

/**
 * ScopedFileProvider —— 零依赖最小化只读文件共享 Provider（android:exported="false"）。
 * 严格解析 res/xml/pc_file_paths.xml，仅放行 <cache-path> 下的白名单子目录，
 * 拒绝 root-path / files-path / external-path、路径穿越与写入打开。
 */
class ScopedFileProvider : ContentProvider() {
    companion object {
        private const val TAG_CACHE_PATH = "cache-path"
        private const val ALLOWED_ALIAS_DIAG = "diag_exports"
        private const val ALLOWED_ALIAS_STAGE = "share_staging"

        private fun authorityFor(ctx: Context): String = "${ctx.packageName}.fileprovider"

        /** 校验相对目录名不含越界字符 */
        private fun isSafeRelDir(path: String): Boolean {
            if (path.isEmpty() || path.startsWith("/") || path.contains('\\')) return false
            val segs = path.trimEnd('/').split('/')
            return segs.isNotEmpty() && segs.all { it.isNotEmpty() && it != "." && it != ".." }
        }

        /** 仅允许 <cache-path> 的两个受控导出子目录生成 content:// URI */
        fun getUriForFile(ctx: Context, file: File): Uri {
            val cacheCanon = ctx.cacheDir.canonicalPath
            val fileCanon = file.canonicalPath
            if (!file.isFile) throw SecurityException("target is not a regular file")
            val aliases = listOf(ALLOWED_ALIAS_DIAG, ALLOWED_ALIAS_STAGE)
            for (alias in aliases) {
                val rootDir = File(cacheCanon, alias).canonicalPath
                if (fileCanon.startsWith(rootDir + File.separator)) {
                    val rel = fileCanon.substring(rootDir.length + 1)
                    if (rel.isEmpty() || rel.contains('/') || rel.startsWith(".")) {
                        throw SecurityException("nested or hidden export path rejected")
                    }
                    return Uri.Builder()
                        .scheme("content")
                        .authority(authorityFor(ctx))
                        .appendPath(alias)
                        .appendPath(rel)
                        .build()
                }
            }
            throw SecurityException("file outside allowed cache export directories")
        }
    }

    private val allowedRoots = mutableMapOf<String, File>()

    override fun onCreate(): Boolean {
        val ctx = context ?: return false
        allowedRoots.clear()
        val parser = ctx.resources.getXml(R.xml.pc_file_paths)
        parser.use { xp ->
            var ev = xp.eventType
            while (ev != XmlPullParser.END_DOCUMENT) {
                if (ev == XmlPullParser.START_TAG) {
                    val tag = xp.name
                    if (tag == TAG_CACHE_PATH) {
                        val name = xp.getAttributeValue(null, "name")?.trim() ?: ""
                        val path = xp.getAttributeValue(null, "path")?.trim() ?: ""
                        if (name.isNotEmpty() && isSafeRelDir(path) &&
                            (name == ALLOWED_ALIAS_DIAG || name == ALLOWED_ALIAS_STAGE)
                        ) {
                            val dir = File(ctx.cacheDir, path.trimEnd('/')).canonicalFile
                            if (dir.path.startsWith(ctx.cacheDir.canonicalPath + File.separator)) {
                                allowedRoots[name] = dir
                            }
                        }
                    } else if (tag != "paths") {
                        // 明确拒绝任何非 cache-path 规则（如 root-path / files-path / external-path）
                        throw SecurityException("forbidden file provider tag: $tag")
                    }
                }
                ev = xp.next()
            }
        }
        return allowedRoots.isNotEmpty()
    }

    private fun resolveAllowedFile(uri: Uri): File {
        val segs = uri.pathSegments
        if (segs.size != 2) throw SecurityException("invalid export uri segments")
        val alias = segs[0]
        val name = segs[1]
        val base = allowedRoots[alias] ?: throw SecurityException("unknown export alias")
        if (name.isEmpty() || name.startsWith(".") || name.contains("..") ||
            name.contains('/') || name.contains('\\')
        ) {
            throw SecurityException("unsafe export filename")
        }
        val target = File(base, name).canonicalFile
        if (!target.path.startsWith(base.canonicalPath + File.separator)) {
            throw SecurityException("export path escape blocked")
        }
        return target
    }

    override fun query(
        uri: Uri,
        projection: Array<out String>?,
        selection: String?,
        selectionArgs: Array<out String>?,
        sortOrder: String?
    ): Cursor {
        val file = resolveAllowedFile(uri)
        val cols = projection ?: arrayOf(OpenableColumns.DISPLAY_NAME, OpenableColumns.SIZE)
        val cursor = MatrixCursor(cols, 1)
        val row = Array<Any?>(cols.size) { idx ->
            when (cols[idx]) {
                OpenableColumns.DISPLAY_NAME -> file.name
                OpenableColumns.SIZE -> if (file.isFile) file.length() else 0L
                else -> null
            }
        }
        cursor.addRow(row)
        return cursor
    }

    override fun getType(uri: Uri): String {
        val file = resolveAllowedFile(uri)
        return when {
            file.name.endsWith(".json", ignoreCase = true) -> "application/json"
            file.name.endsWith(".txt", ignoreCase = true) ||
                file.name.endsWith(".log", ignoreCase = true) -> "text/plain"
            else -> "application/octet-stream"
        }
    }

    override fun openFile(uri: Uri, mode: String): ParcelFileDescriptor {
        if (mode != "r") throw SecurityException("only read-only access is allowed")
        val file = resolveAllowedFile(uri)
        if (!file.isFile) throw FileNotFoundException("export file not found")
        return ParcelFileDescriptor.open(file, ParcelFileDescriptor.MODE_READ_ONLY)
    }

    override fun insert(uri: Uri, values: ContentValues?): Uri? =
        throw UnsupportedOperationException("read-only provider")

    override fun delete(uri: Uri, selection: String?, selectionArgs: Array<out String>?): Int =
        throw UnsupportedOperationException("read-only provider")

    override fun update(
        uri: Uri,
        values: ContentValues?,
        selection: String?,
        selectionArgs: Array<out String>?
    ): Int = throw UnsupportedOperationException("read-only provider")
}
