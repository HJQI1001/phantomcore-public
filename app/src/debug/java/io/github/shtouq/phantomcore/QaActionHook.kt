package io.github.shtouq.phantomcore

import android.content.Context
import android.content.Intent
import io.github.shtouq.phantomcore.ksu.ModuleInstaller
import org.json.JSONArray
import org.json.JSONObject
import java.io.File
import java.util.concurrent.Executor

/**
 * QaActionHook（仅 debug/qa 源集编译，release 构建完全不包含此实现）。
 * 接受验收 Intent 执行模块、Recovery v3 与 PhoneInjection 的真实业务接口并原子落盘诊断结果。
 */
object QaActionHook {
    private fun writeDiagJson(app: Context, fileName: String, obj: JSONObject) {
        val dst = File(app.filesDir, "diag/$fileName")
        dst.parentFile?.mkdirs()
        val tmp = File(dst.parentFile, "$fileName.tmp")
        tmp.writeText(obj.toString(), Charsets.UTF_8)
        tmp.renameTo(dst)
    }

    private fun safeInsideFilesDir(app: Context, relPath: String): File? {
        if (relPath.isEmpty()) return null
        val f = File(app.filesDir, relPath)
        val root = app.filesDir.canonicalPath + File.separator
        return if (f.canonicalPath.startsWith(root)) f else null
    }

    fun handleIntent(app: Context, srcIntent: Intent?, worker: Executor) {
        if (srcIntent == null) return
        handleModuleAction(app, srcIntent, worker)
        handleRecoveryAction(app, srcIntent, worker)
        handlePhoneInjAction(app, srcIntent, worker)
        handleCloneAction(app, srcIntent, worker)
        handleDiagAction(app, srcIntent, worker)
    }

    private fun handleModuleAction(app: Context, srcIntent: Intent, worker: Executor) {
        val action = srcIntent.getStringExtra("pc.module.action") ?: return
        val arg = srcIntent.getStringExtra("pc.module.arg") ?: ""
        worker.execute {
            val outObj = JSONObject().put("action", action)
            try {
                when (action) {
                    "install" -> {
                        val f = safeInsideFilesDir(app, arg)
                        if (f == null) {
                            outObj.put("ok", false).put("message", "zip path outside filesDir")
                        } else {
                            val r = ModuleInstaller.install(app, f)
                            outObj.put("ok", r.ok).put("moduleId", r.moduleId).put("message", r.message)
                        }
                    }
                    "enable" -> outObj.put("ok", ModuleInstaller.setEnabled(app, arg, true))
                    "disable" -> outObj.put("ok", ModuleInstaller.setEnabled(app, arg, false))
                    "uninstall" -> outObj.put("ok", ModuleInstaller.uninstall(app, arg))
                    "list" -> outObj.put("ok", true).put("modules", JSONArray(ModuleInstaller.listModulesJson(app)))
                    else -> outObj.put("ok", false).put("message", "unknown action")
                }
            } catch (t: Throwable) {
                outObj.put("ok", false).put("message", t.message ?: t.javaClass.simpleName)
            }
            writeDiagJson(app, "module_action.json", outObj)
        }
    }

    private fun handleRecoveryAction(app: Context, srcIntent: Intent, worker: Executor) {
        val action = srcIntent.getStringExtra("pc.recovery.action") ?: return
        val arg = srcIntent.getStringExtra("pc.recovery.arg") ?: ""
        val arg2 = srcIntent.getStringExtra("pc.recovery.arg2") ?: ""
        worker.execute {
            val outObj = JSONObject().put("action", action)
            try {
                when (action) {
                    "apply_patch", "apply_patch_crash" -> {
                        val f = safeInsideFilesDir(app, arg)
                        if (f == null) {
                            outObj.put("ok", false).put("message", "patch path outside filesDir")
                        } else {
                            val r = RecoveryManager.applyDeclarativePatch(
                                app, f, SafeMode.DEFAULT_INSTANCE,
                                if (action == "apply_patch_crash") RecoveryManager.STATE_APPLYING else "",
                                action == "apply_patch_crash"
                            )
                            outObj.put("ok", r.ok).put("state", r.state)
                                .put("txnId", r.txnId).put("snapshotId", r.snapshotId)
                                .put("message", r.message)
                        }
                    }
                    "install_module_txn" -> {
                        val f = safeInsideFilesDir(app, arg)
                        if (f == null) {
                            outObj.put("ok", false).put("message", "zip path outside filesDir")
                        } else {
                            val r = RecoveryManager.installModuleTransaction(app, f)
                            outObj.put("ok", r.ok).put("state", r.state)
                                .put("txnId", r.txnId).put("snapshotId", r.snapshotId)
                                .put("message", r.message)
                        }
                    }
                    "pin_backup" -> outObj.put("ok", RecoveryManager.setBackupPinned(app, arg, true))
                    "unpin_backup" -> outObj.put("ok", RecoveryManager.setBackupPinned(app, arg, false))
                    "seed_retention" -> {
                        val parts = arg2.split(',')
                        val ageDays = parts.getOrNull(0)?.toLongOrNull() ?: 8L
                        val boots = parts.getOrNull(1)?.toIntOrNull() ?: 2
                        val lastOk = (parts.getOrNull(2) ?: "1") == "1"
                        outObj.put("ok", RecoveryManager.adjustRetentionForTest(app, arg, ageDays, boots, lastOk))
                    }
                    "safe_mode_on" -> outObj.put("ok", SafeMode.disableAllPatchesAndRoot(app))
                    "safe_mode_off" -> outObj.put("ok", SafeMode.clear(app))
                    "status" -> outObj.put("ok", true).put("status", JSONObject(RecoveryManager.statusJson(app)))
                    else -> outObj.put("ok", false).put("message", "unknown action")
                }
            } catch (t: Throwable) {
                outObj.put("ok", false).put("message", t.message ?: t.javaClass.simpleName)
            }
            writeDiagJson(app, "recovery_action.json", outObj)
        }
    }

    private fun handlePhoneInjAction(app: Context, srcIntent: Intent, worker: Executor) {
        val action = srcIntent.getStringExtra("pc.phoneinj.action") ?: return
        val arg = srcIntent.getStringExtra("pc.phoneinj.arg") ?: ""
        val arg2 = srcIntent.getStringExtra("pc.phoneinj.arg2") ?: ""
        worker.execute {
            val outObj = JSONObject().put("action", action)
            try {
                when (action) {
                    "analyze_and_seal" -> {
                        val f = safeInsideFilesDir(app, arg)
                        if (f == null) {
                            outObj.put("ok", false).put("reason", "apk path outside filesDir")
                        } else {
                            val r = PhoneInjectionAnalyzer.analyzeAndSeal(app, f, arg2)
                            outObj.put("ok", r.ok).put("matched", r.matched)
                                .put("reason", r.reason).put("sha256", r.sha256)
                                .put("sizeBytes", r.sizeBytes).put("hasArsc", r.hasArsc)
                                .put("manifestFormat", r.manifestFormat)
                                .put("guestPath", r.guestPath).put("sealPath", r.sealPath)
                        }
                    }
                    "analyze_only" -> {
                        val f = safeInsideFilesDir(app, arg)
                        if (f == null) {
                            outObj.put("ok", false).put("reason", "apk path outside filesDir")
                        } else {
                            val r = PhoneInjectionAnalyzer.analyzeApk(f)
                            outObj.put("ok", r.ok).put("matched", r.matched)
                                .put("reason", r.reason).put("sha256", r.sha256)
                                .put("sizeBytes", r.sizeBytes).put("hasArsc", r.hasArsc)
                                .put("manifestFormat", r.manifestFormat)
                        }
                    }
                    "enable" -> outObj.put("ok", PhoneInjectionAnalyzer.setEnabled(app, true))
                    "disable" -> outObj.put("ok", PhoneInjectionAnalyzer.setEnabled(app, false))
                    "clear" -> outObj.put("ok", PhoneInjectionAnalyzer.clearPlan(app))
                    "status" -> outObj.put("ok", true).put("status", JSONObject(PhoneInjectionAnalyzer.statusJson(app)))
                    else -> outObj.put("ok", false).put("reason", "unknown action")
                }
            } catch (t: Throwable) {
                outObj.put("ok", false).put("reason", t.message ?: t.javaClass.simpleName)
            }
            writeDiagJson(app, "phoneinj_action.json", outObj)
        }
    }

    private fun handleCloneAction(app: Context, srcIntent: Intent, worker: Executor) {
        val action = srcIntent.getStringExtra("pc.clone.action") ?: return
        val arg = srcIntent.getStringExtra("pc.clone.arg") ?: ""
        worker.execute {
            val outObj = JSONObject().put("action", action)
            try {
                val res = when (action) {
                    "scan_host" -> io.github.shtouq.phantomcore.clone.HostSystemCloner.scan(app, File("/"))
                    "assemble_host" -> io.github.shtouq.phantomcore.clone.HostSystemCloner.assembleIfReady(app, File("/"))
                    "scan_dir" -> {
                        val f = safeInsideFilesDir(app, arg)
                        if (f == null) null else io.github.shtouq.phantomcore.clone.HostSystemCloner.scan(app, f)
                    }
                    "assemble_dir" -> {
                        val f = safeInsideFilesDir(app, arg)
                        if (f == null) null else io.github.shtouq.phantomcore.clone.HostSystemCloner.assembleIfReady(app, f)
                    }
                    "clear" -> {
                        outObj.put("ok", io.github.shtouq.phantomcore.clone.HostSystemCloner.clear(app))
                        null
                    }
                    "status" -> {
                        outObj.put("ok", true)
                            .put("status", JSONObject(io.github.shtouq.phantomcore.clone.HostSystemCloner.statusJson(app)))
                        null
                    }
                    else -> {
                        outObj.put("ok", false).put("summary", "unknown action")
                        null
                    }
                }
                if (res != null) {
                    val r = res.report
                    outObj.put("ok", res.ok)
                        .put("status", res.status)
                        .put("exitCode", res.exitCode)
                        .put("summary", res.summary)
                        .put("reportPath", res.reportPath)
                        .put("assembledDir", res.assembledDir)
                        .put("closureFileCount", r.optInt("closureFileCount", 0))
                        .put("missingRequiredCount", r.optJSONArray("missingRequired")?.length() ?: 0)
                        .put("deniedRequiredCount", r.optJSONArray("deniedRequired")?.length() ?: 0)
                        .put("missingNeededCount", r.optJSONArray("missingNeeded")?.length() ?: 0)
                        .put("alignHostFailCount", r.optJSONArray("alignHostFailures")?.length() ?: 0)
                        .put("align16kFailCount", r.optJSONArray("align16kFailures")?.length() ?: 0)
                        .put("invalidElfCount", r.optJSONArray("invalidElfs")?.length() ?: 0)
                        .put("gsiImportRecommended", r.optBoolean("gsiImportRecommended", true))
                } else if (action == "scan_dir" || action == "assemble_dir") {
                    outObj.put("ok", false).put("summary", "dir path outside filesDir")
                }
            } catch (t: Throwable) {
                outObj.put("ok", false).put("summary", t.message ?: t.javaClass.simpleName)
            }
            writeDiagJson(app, "clone_action.json", outObj)
        }
    }

    private fun awaitStopDecision(app: Context): JSONObject? {
        val f = File(app.filesDir, "diag/stop_receiver_last.json")
        for (i in 0 until 20) {
            if (f.isFile) {
                return try { JSONObject(f.readText(Charsets.UTF_8)) } catch (_: Throwable) { null }
            }
            try { Thread.sleep(100L) } catch (_: InterruptedException) { break }
        }
        return null
    }

    private fun handleDiagAction(app: Context, srcIntent: Intent, worker: Executor) {
        val action = srcIntent.getStringExtra("pc.diag.action") ?: return
        val arg = srcIntent.getStringExtra("pc.diag.arg") ?: ""
        worker.execute {
            val outObj = JSONObject().put("action", action)
            try {
                when (action) {
                    "export_bundle" -> {
                        val r = io.github.shtouq.phantomcore.diag.CrashReportBundle.generateBundle(app, arg)
                        outObj.put("ok", r.ok)
                            .put("fileName", r.fileName)
                            .put("filePath", r.filePath)
                            .put("contentUri", r.contentUri)
                            .put("gitCommitSha", r.gitCommitSha)
                            .put("stackFingerprint", r.stackFingerprint)
                            .put("issueUrl", r.issueUrl)
                            .put("leakDetected", r.leakDetected)
                            .put("lastLeakBlocked", io.github.shtouq.phantomcore.diag.CrashReportBundle.isLeakBlocked())
                    }
                    "record_crash" -> {
                        io.github.shtouq.phantomcore.diag.CrashReportBundle.recordCrashEvent(
                            app, "qa_crash_capture", arg
                        )
                        outObj.put("ok", true)
                    }
                    "test_share_intent" -> {
                        val r = io.github.shtouq.phantomcore.diag.CrashReportBundle.generateBundle(app, arg)
                        if (!r.ok || r.leakDetected || r.contentUri.isEmpty()) {
                            outObj.put("ok", false)
                                .put("leakDetected", r.leakDetected)
                                .put("reason", "bundle_blocked_by_leak_gate")
                        } else {
                            val si = io.github.shtouq.phantomcore.diag.CrashReportBundle.buildShareIntent(app, r.contentUri)
                            val hasGrant = (si.flags and Intent.FLAG_GRANT_READ_URI_PERMISSION) != 0
                            val clipUri = si.clipData?.getItemAt(0)?.uri
                            val readBytes = if (clipUri != null) {
                                app.contentResolver.openInputStream(clipUri)?.use { it.readBytes().size } ?: -1
                            } else -1
                            outObj.put("ok", hasGrant && readBytes > 0)
                                .put("hasGrantFlag", hasGrant)
                                .put("clipUri", clipUri?.toString() ?: "")
                                .put("readBytes", readBytes)
                                .put("stackFingerprint", r.stackFingerprint)
                        }
                    }
                    "test_provider_escape" -> {
                        val escapeBlocked = try {
                            io.github.shtouq.phantomcore.diag.ScopedFileProvider.getUriForFile(
                                app, File(app.filesDir, "run/pids.json")
                            )
                            false
                        } catch (_: SecurityException) {
                            true
                        }
                        val dir = File(app.cacheDir, "diag_exports")
                        dir.mkdirs()
                        val sample = File(dir, "provider-check.json")
                        sample.writeText("{\"ok\":true}", Charsets.UTF_8)
                        val allowedUri = try {
                            io.github.shtouq.phantomcore.diag.ScopedFileProvider.getUriForFile(app, sample).toString()
                        } catch (_: Throwable) {
                            ""
                        }
                        val allowedOk = allowedUri.startsWith("content://${app.packageName}.fileprovider/diag_exports/")
                        sample.delete()
                        outObj.put("ok", escapeBlocked && allowedOk)
                            .put("escapeBlocked", escapeBlocked)
                            .put("allowedOk", allowedOk)
                            .put("allowedUri", allowedUri)
                    }
                    "test_stop_wrong_token", "test_stop_wrong_instance", "test_stop_valid" -> {
                        val sess = io.github.shtouq.phantomcore.diag.GuestStopReceiver.currentSession()
                        if (sess == null) {
                            outObj.put("ok", false).put("reason", "no_active_session")
                        } else {
                            File(app.filesDir, "diag/stop_receiver_last.json").delete()
                            val sendTok = if (action == "test_stop_wrong_token") {
                                "00000000000000000000000000000000"
                            } else sess.actionToken
                            val sendInst = if (action == "test_stop_wrong_instance") {
                                "wrong_inst"
                            } else sess.instanceId
                            val bi = Intent(app, io.github.shtouq.phantomcore.diag.GuestStopReceiver::class.java)
                                .setAction(io.github.shtouq.phantomcore.diag.GuestStopReceiver.ACTION_STOP_GUEST)
                                .putExtra(io.github.shtouq.phantomcore.diag.GuestStopReceiver.EXTRA_ACTION_TOKEN, sendTok)
                                .putExtra(io.github.shtouq.phantomcore.diag.GuestStopReceiver.EXTRA_INSTANCE_ID, sendInst)
                            app.sendBroadcast(bi)
                            val dec = awaitStopDecision(app)
                            outObj.put("ok", dec != null)
                                .put("decision", dec ?: JSONObject())
                        }
                    }
                    "clear" -> {
                        val c = io.github.shtouq.phantomcore.diag.CrashReportBundle.clearExports(app, clearCrashLog = true)
                        File(app.filesDir, "diag/stop_receiver_last.json").delete()
                        outObj.put("ok", c)
                    }
                    "status" -> {
                        outObj.put("ok", true)
                            .put("status", JSONObject(io.github.shtouq.phantomcore.diag.CrashReportBundle.statusJson(app)))
                    }
                    else -> outObj.put("ok", false).put("reason", "unknown action")
                }
            } catch (t: Throwable) {
                outObj.put("ok", false).put("reason", t.message ?: t.javaClass.simpleName)
            }
            writeDiagJson(app, "diag_action.json", outObj)
        }
    }
}
