package io.github.shtouq.phantomcore.ksu

import android.app.Activity
import android.graphics.Color
import android.graphics.Typeface
import android.os.Bundle
import android.os.Handler
import android.os.Looper
import android.text.InputType
import android.view.ViewGroup.LayoutParams.MATCH_PARENT
import android.view.ViewGroup.LayoutParams.WRAP_CONTENT
import android.widget.Button
import android.widget.CheckBox
import android.widget.EditText
import android.widget.LinearLayout
import android.widget.ScrollView
import android.widget.Switch
import android.widget.TextView
import java.io.File
import java.util.concurrent.Executors

/**
 * KsuConsoleActivity —— 宿主机无痕 KernelSU 控制台（android:exported="false"）。
 * 通过 ctl.sock 的 PC_CTL_KSU_SYNC / STATUS / OVL_RELOAD 管理 UID 授权与视图隔离，
 * 不在 Guest 磁盘释放任何 su 或管理器 APK。
 */
class KsuConsoleActivity : Activity() {
    private val ui = Handler(Looper.getMainLooper())
    private val worker = Executors.newSingleThreadExecutor()

    private lateinit var statusView: TextView
    private lateinit var msgView: TextView
    private lateinit var legacySwitch: Switch
    private lateinit var profileList: LinearLayout
    private lateinit var moduleList: LinearLayout
    private lateinit var recStatusView: TextView
    private lateinit var backupList: LinearLayout
    private lateinit var phoneInjStatusView: TextView
    private lateinit var phoneInjToggleBtn: Button
    private lateinit var cloneStatusView: TextView
    private lateinit var diagStatusView: TextView
    private lateinit var issuePrefillBtn: Button
    private lateinit var shareBundleBtn: Button
    private var phoneInjEnabled = false
    private var suppressSwitch = false
    private var currentPolicy = KsuRepository.KsuPolicy()

    override fun onCreate(savedInstanceState: Bundle?) {
        super.onCreate(savedInstanceState)
        val scroll = ScrollView(this)
        val root = LinearLayout(this).apply {
            orientation = LinearLayout.VERTICAL
            setPadding(24, 24, 24, 24)
        }
        scroll.addView(root, MATCH_PARENT, WRAP_CONTENT)

        val title = TextView(this).apply {
            text = "KSU 宿主机无痕控制台"
            textSize = 18f
            setTypeface(typeface, Typeface.BOLD)
        }
        root.addView(title)

        val tip = TextView(this).apply {
            text = "主协议：reboot Supercall -> 匿名 [ksu_driver] FD（Guest 磁盘零 su / 零管理器）"
            textSize = 12f
            setTextColor(Color.DKGRAY)
            setPadding(0, 6, 0, 12)
        }
        root.addView(tip)

        statusView = TextView(this).apply {
            typeface = Typeface.MONOSPACE
            textSize = 11f
            setBackgroundColor(Color.rgb(0xee, 0xee, 0xee))
            setPadding(12, 12, 12, 12)
            text = "状态读取中..."
        }
        root.addView(statusView, LinearLayout.LayoutParams(MATCH_PARENT, WRAP_CONTENT))

        msgView = TextView(this).apply {
            textSize = 12f
            setTextColor(Color.rgb(0x1b, 0x5e, 0x20))
            setPadding(0, 8, 0, 8)
        }
        root.addView(msgView)

        val actionBar = LinearLayout(this).apply { orientation = LinearLayout.HORIZONTAL }
        actionBar.addView(Button(this).apply {
            text = "刷新状态"
            setOnClickListener { refreshAll() }
        })
        actionBar.addView(Button(this).apply {
            text = "重载 Overlay"
            setOnClickListener {
                worker.execute {
                    val (rc, body) = KsuRepository.reloadOverlay(this@KsuConsoleActivity)
                    ui.post { msgView.text = "Overlay 重载 rc=$rc: $body" }
                }
            }
        })
        root.addView(actionBar)

        legacySwitch = Switch(this).apply {
            text = "启用旧版 prctl(0xDEADBEEF) 兼容（默认关闭）"
            setPadding(0, 12, 0, 12)
            setOnCheckedChangeListener { _, checked ->
                if (suppressSwitch) return@setOnCheckedChangeListener
                applyPolicy(currentPolicy.copy(legacyPrctl = checked))
            }
        }
        root.addView(legacySwitch)

        // 新增 / 更新 UID 策略表单
        val formHeader = TextView(this).apply {
            text = "添加或更新 UID 规则"
            setTypeface(typeface, Typeface.BOLD)
            setPadding(0, 12, 0, 4)
        }
        root.addView(formHeader)

        val uidInput = EditText(this).apply {
            hint = "UID（如 2000）"
            inputType = InputType.TYPE_CLASS_NUMBER
        }
        val pkgInput = EditText(this).apply {
            hint = "包名（可选，如 com.android.shell）"
            setSingleLine()
        }
        val allowCheck = CheckBox(this).apply { text = "允许提权 (ALLOW_SU)" }
        val umntCheck = CheckBox(this).apply { text = "视图隔离 (UMOUNT_MODULES)" }
        val saveBtn = Button(this).apply {
            text = "保存并同步"
            setOnClickListener {
                val uid = uidInput.text.toString().trim().toIntOrNull()
                if (uid == null || uid < 0) {
                    msgView.text = "请输入合法的非负整数 UID"
                    return@setOnClickListener
                }
                val flags = (if (allowCheck.isChecked) KsuRepository.FLAG_ALLOW_SU else 0) or
                    (if (umntCheck.isChecked) KsuRepository.FLAG_UMOUNT_MODULES else 0)
                val entry = KsuRepository.KsuProfile(
                    uid = uid,
                    flags = flags,
                    targetUid = 0,
                    targetGid = 0,
                    capEffective = if (allowCheck.isChecked) 0x3FFFFFFFFFL else 0L,
                    packageName = pkgInput.text.toString().trim(),
                    selinuxDomain = "u:r:shell:s0"
                )
                val updated = currentPolicy.profiles.toMutableList()
                val idx = updated.indexOfFirst { it.uid == uid }
                if (idx >= 0) updated[idx] = entry else updated.add(entry)
                applyPolicy(currentPolicy.copy(profiles = updated))
            }
        }
        root.addView(uidInput)
        root.addView(pkgInput)
        root.addView(allowCheck)
        root.addView(umntCheck)
        root.addView(saveBtn)

        val listHeader = TextView(this).apply {
            text = "当前 UID 策略列表"
            setTypeface(typeface, Typeface.BOLD)
            setPadding(0, 16, 0, 8)
        }
        root.addView(listHeader)

        profileList = LinearLayout(this).apply { orientation = LinearLayout.VERTICAL }
        root.addView(profileList, LinearLayout.LayoutParams(MATCH_PARENT, WRAP_CONTENT))

        // M3-1c：模块管理（Magisk / KSU .zip 防炸弹安装、启停、卸载）
        val modHeader = TextView(this).apply {
            text = "模块管理 (Magisk / KSU)"
            setTypeface(typeface, Typeface.BOLD)
            setPadding(0, 20, 0, 6)
        }
        root.addView(modHeader)

        val modPathInput = EditText(this).apply {
            hint = "模块 ZIP 路径（App files 目录内相对路径）"
            setSingleLine()
        }
        val modInstallBtn = Button(this).apply {
            text = "安装模块"
            setOnClickListener {
                val rel = modPathInput.text.toString().trim()
                if (rel.isEmpty()) {
                    msgView.text = "请输入模块 ZIP 路径"
                    return@setOnClickListener
                }
                worker.execute {
                    val f = File(filesDir, rel)
                    val res = if (!f.canonicalPath.startsWith(filesDir.canonicalPath + File.separator)) {
                        ModuleInstaller.InstallResult(false, "", "路径超出 App 私有目录")
                    } else {
                        ModuleInstaller.install(this@KsuConsoleActivity, f)
                    }
                    val mods = ModuleInstaller.listModules(this@KsuConsoleActivity)
                    ui.post {
                        if (isDestroyed) return@post
                        msgView.text = res.message
                        renderModules(mods)
                    }
                }
            }
        }
        root.addView(modPathInput)
        root.addView(modInstallBtn)

        moduleList = LinearLayout(this).apply { orientation = LinearLayout.VERTICAL }
        root.addView(moduleList, LinearLayout.LayoutParams(MATCH_PARENT, WRAP_CONTENT))

        val recTitle = TextView(this).apply {
            text = "安全模式与事务恢复 (Recovery v3)"
            textSize = 15f
            setTypeface(typeface, Typeface.BOLD)
            setPadding(0, 18, 0, 6)
        }
        root.addView(recTitle)

        recStatusView = TextView(this).apply {
            typeface = Typeface.MONOSPACE
            textSize = 11f
            setBackgroundColor(Color.rgb(0xee, 0xee, 0xee))
            setPadding(12, 10, 12, 10)
            text = "恢复状态读取中..."
        }
        root.addView(recStatusView, LinearLayout.LayoutParams(MATCH_PARENT, WRAP_CONTENT))

        val safeBar = LinearLayout(this).apply { orientation = LinearLayout.HORIZONTAL }
        safeBar.addView(Button(this).apply {
            text = "一键安全模式"
            setOnClickListener {
                worker.execute {
                    val ok = io.github.shtouq.phantomcore.SafeMode.disableAllPatchesAndRoot(this@KsuConsoleActivity)
                    ui.post {
                        if (isDestroyed) return@post
                        msgView.text = if (ok) "已进入安全模式（下次启动跳过全部补丁/模块/Root，userdata 保留）" else "安全模式置位失败"
                        refreshAll()
                    }
                }
            }
        })
        safeBar.addView(Button(this).apply {
            text = "退出安全模式"
            setOnClickListener {
                worker.execute {
                    val ok = io.github.shtouq.phantomcore.SafeMode.clear(this@KsuConsoleActivity)
                    ui.post {
                        if (isDestroyed) return@post
                        msgView.text = if (ok) "已退出安全模式并恢复策略同步" else "退出安全模式失败"
                        refreshAll()
                    }
                }
            }
        })
        root.addView(safeBar)

        backupList = LinearLayout(this).apply { orientation = LinearLayout.VERTICAL }
        root.addView(backupList, LinearLayout.LayoutParams(MATCH_PARENT, WRAP_CONTENT))

        // M3-2c：PhoneInjection 定向封存控制卡片
        val piTitle = TextView(this).apply {
            text = "PhoneInjection 定向封存"
            textSize = 15f
            setTypeface(typeface, Typeface.BOLD)
            setPadding(0, 18, 0, 6)
        }
        root.addView(piTitle)

        phoneInjStatusView = TextView(this).apply {
            typeface = Typeface.MONOSPACE
            textSize = 11f
            setBackgroundColor(Color.rgb(0xee, 0xee, 0xee))
            setPadding(12, 10, 12, 10)
            text = "封存状态读取中..."
        }
        root.addView(phoneInjStatusView, LinearLayout.LayoutParams(MATCH_PARENT, WRAP_CONTENT))

        val piBar = LinearLayout(this).apply { orientation = LinearLayout.HORIZONTAL }
        phoneInjToggleBtn = Button(this).apply {
            text = "启用封存"
            setOnClickListener {
                worker.execute {
                    val target = !phoneInjEnabled
                    val ok = io.github.shtouq.phantomcore.PhoneInjectionAnalyzer.setEnabled(
                        this@KsuConsoleActivity, target
                    )
                    ui.post {
                        if (isDestroyed) return@post
                        msgView.text = if (ok) {
                            if (target) "PhoneInjection 封存已启用" else "PhoneInjection 封存已暂停"
                        } else {
                            "当前无封存计划可切换"
                        }
                        refreshAll()
                    }
                }
            }
        }
        piBar.addView(phoneInjToggleBtn)
        piBar.addView(Button(this).apply {
            text = "清空封存计划"
            setOnClickListener {
                worker.execute {
                    val ok = io.github.shtouq.phantomcore.PhoneInjectionAnalyzer.clearPlan(this@KsuConsoleActivity)
                    ui.post {
                        if (isDestroyed) return@post
                        msgView.text = if (ok) "已清空 PhoneInjection 封存计划（原文件未改）" else "清空封存计划失败"
                        refreshAll()
                    }
                }
            }
        })
        root.addView(piBar)

        // M3-2d：克隆本机系统（免 Root 只读体检与闭包门禁）
        val cloneTitle = TextView(this).apply {
            text = "克隆本机系统（免 Root 只读体检）"
            textSize = 15f
            setTypeface(typeface, Typeface.BOLD)
            setPadding(0, 18, 0, 6)
        }
        root.addView(cloneTitle)

        cloneStatusView = TextView(this).apply {
            typeface = Typeface.MONOSPACE
            textSize = 11f
            setBackgroundColor(Color.rgb(0xee, 0xee, 0xee))
            setPadding(12, 10, 12, 10)
            text = "尚未执行本机只读体检"
        }
        root.addView(cloneStatusView, LinearLayout.LayoutParams(MATCH_PARENT, WRAP_CONTENT))

        val cloneBar = LinearLayout(this).apply { orientation = LinearLayout.HORIZONTAL }
        cloneBar.addView(Button(this).apply {
            text = "只读体检本机"
            setOnClickListener {
                msgView.text = "正在免 Root 只读扫描本机系统分区..."
                worker.execute {
                    val r = io.github.shtouq.phantomcore.clone.HostSystemCloner.scan(this@KsuConsoleActivity)
                    ui.post {
                        if (isDestroyed) return@post
                        msgView.text = "${r.status} (rc=${r.exitCode})：${r.summary}"
                        refreshAll()
                    }
                }
            }
        })
        cloneBar.addView(Button(this).apply {
            text = "尝试组装镜像"
            setOnClickListener {
                msgView.text = "正在校验闭包并决定是否允许组装..."
                worker.execute {
                    val r = io.github.shtouq.phantomcore.clone.HostSystemCloner.assembleIfReady(this@KsuConsoleActivity)
                    ui.post {
                        if (isDestroyed) return@post
                        msgView.text = "${r.status} (rc=${r.exitCode})：${r.summary}"
                        refreshAll()
                    }
                }
            }
        })
        root.addView(cloneBar)

        // M3-2e：崩溃排错与脱敏导出（纯 GitHub 闭环，客户端零令牌）
        val diagTitle = TextView(this).apply {
            text = "崩溃排错与脱敏导出（纯 GitHub 闭环）"
            textSize = 15f
            setTypeface(typeface, Typeface.BOLD)
            setPadding(0, 18, 0, 6)
        }
        root.addView(diagTitle)

        diagStatusView = TextView(this).apply {
            typeface = Typeface.MONOSPACE
            textSize = 11f
            setBackgroundColor(Color.rgb(0xee, 0xee, 0xee))
            setPadding(12, 10, 12, 10)
            text = "提交哈希读取中..."
        }
        root.addView(diagStatusView, LinearLayout.LayoutParams(MATCH_PARENT, WRAP_CONTENT))

        val diagBar = LinearLayout(this).apply { orientation = LinearLayout.HORIZONTAL }
        diagBar.addView(Button(this).apply {
            text = "仅导出脱敏包"
            setOnClickListener {
                worker.execute {
                    val res = io.github.shtouq.phantomcore.diag.CrashReportBundle.generateBundle(
                        this@KsuConsoleActivity,
                        ""
                    )
                    ui.post {
                        if (isDestroyed) return@post
                        msgView.text = if (res.ok && !res.leakDetected) {
                            "已导出脱敏包：${res.fileName}（指纹：${res.stackFingerprint}）"
                        } else {
                            "检测到残留敏感信息，已拦截导出（未落盘、无外发链接）"
                        }
                        refreshAll()
                    }
                }
            }
        })
        issuePrefillBtn = Button(this).apply {
            text = "预填 GitHub Issue"
            setOnClickListener {
                worker.execute {
                    val res = io.github.shtouq.phantomcore.diag.CrashReportBundle.generateBundle(
                        this@KsuConsoleActivity,
                        ""
                    )
                    ui.post {
                        if (isDestroyed) return@post
                        if (!res.ok || res.leakDetected || res.issueUrl.isEmpty()) {
                            isEnabled = false
                            shareBundleBtn.isEnabled = false
                            msgView.text = "检测到残留敏感信息，已禁用预填 Issue 与分享"
                            refreshAll()
                            return@post
                        }
                        try {
                            startActivity(
                                android.content.Intent(
                                    android.content.Intent.ACTION_VIEW,
                                    android.net.Uri.parse(res.issueUrl)
                                )
                            )
                            msgView.text = "已打开预填 Issue 页面（指纹：${res.stackFingerprint}）"
                        } catch (_: android.content.ActivityNotFoundException) {
                            msgView.text = "未找到浏览器，已保留脱敏包：${res.fileName}"
                        }
                        refreshAll()
                    }
                }
            }
        }
        shareBundleBtn = Button(this).apply {
            text = "分享脱敏包"
            setOnClickListener {
                worker.execute {
                    val res = io.github.shtouq.phantomcore.diag.CrashReportBundle.generateBundle(
                        this@KsuConsoleActivity,
                        ""
                    )
                    ui.post {
                        if (isDestroyed) return@post
                        if (!res.ok || res.leakDetected || res.contentUri.isEmpty()) {
                            isEnabled = false
                            issuePrefillBtn.isEnabled = false
                            msgView.text = "检测到残留敏感信息，已禁用分享与预填 Issue"
                            refreshAll()
                            return@post
                        }
                        try {
                            val si = io.github.shtouq.phantomcore.diag.CrashReportBundle.buildShareIntent(
                                this@KsuConsoleActivity, res.contentUri
                            )
                            startActivity(android.content.Intent.createChooser(si, "分享脱敏诊断包"))
                            msgView.text = "已发起只读授权分享：${res.fileName}"
                        } catch (_: android.content.ActivityNotFoundException) {
                            msgView.text = "未找到分享目标，已保留脱敏包：${res.fileName}"
                        }
                        refreshAll()
                    }
                }
            }
        }
        diagBar.addView(issuePrefillBtn)
        diagBar.addView(shareBundleBtn)
        root.addView(diagBar)

        setContentView(scroll)
        refreshAll()
    }

    override fun onDestroy() {
        worker.shutdown()
        super.onDestroy()
    }

    private fun refreshAll() {
        worker.execute {
            val loaded = KsuRepository.load(this@KsuConsoleActivity)
            val (rc, body) = KsuRepository.fetchStatus(this@KsuConsoleActivity)
            val mods = ModuleInstaller.listModules(this@KsuConsoleActivity)
            val safeOn = io.github.shtouq.phantomcore.SafeMode.isEnabled(this@KsuConsoleActivity)
            val ret = io.github.shtouq.phantomcore.RecoveryManager.loadRetention(this@KsuConsoleActivity)
            val recJson = io.github.shtouq.phantomcore.RecoveryManager.statusJson(this@KsuConsoleActivity)
            val txnState = try {
                org.json.JSONObject(recJson).optJSONObject("journal")?.optString("state", "CLEAN") ?: "CLEAN"
            } catch (_: Throwable) { "CLEAN" }
            val piObj = try {
                org.json.JSONObject(io.github.shtouq.phantomcore.PhoneInjectionAnalyzer.statusJson(this@KsuConsoleActivity))
            } catch (_: Throwable) { org.json.JSONObject() }
            val piEnabled = piObj.optBoolean("enabled", false)
            val piActive = piObj.optBoolean("active", false)
            val piSuppressed = piObj.optBoolean("safeModeSuppressed", false)
            val piCount = piObj.optInt("entryCount", 0)
            val cloneObj = try {
                org.json.JSONObject(io.github.shtouq.phantomcore.clone.HostSystemCloner.statusJson(this@KsuConsoleActivity))
            } catch (_: Throwable) { org.json.JSONObject() }
            val cloneStatus = cloneObj.optString("status", "NONE")
            val cloneFiles = cloneObj.optInt("closureFileCount", 0)
            val cloneMiss = cloneObj.optJSONArray("missingNeeded")?.length() ?: cloneObj.optInt("missingNeededCount", 0)
            val cloneDenied = cloneObj.optJSONArray("deniedRequired")?.length() ?: cloneObj.optInt("deniedRequiredCount", 0)
            val cloneSummary = cloneObj.optString("summary", "点击「只读体检本机」执行免 Root 扫描")
            val diagObj = try {
                org.json.JSONObject(io.github.shtouq.phantomcore.diag.CrashReportBundle.statusJson(this@KsuConsoleActivity))
            } catch (_: Throwable) { org.json.JSONObject() }
            val diagSha = diagObj.optString("gitCommitSha", "0000000")
            val diagCnt = diagObj.optInt("bundleCount", 0)
            val diagFp = diagObj.optString("latestFingerprint", "").ifEmpty { "-" }
            val diagLeakBlocked = diagObj.optBoolean("lastLeakBlocked", false)
            ui.post {
                if (isDestroyed) return@post
                currentPolicy = loaded
                suppressSwitch = true
                legacySwitch.isChecked = loaded.legacyPrctl
                suppressSwitch = false
                statusView.text = if (rc == 0) {
                    "ctl 状态 (rc=0):\n$body"
                } else {
                    "ctl 状态不可用 (rc=$rc): $body"
                }
                recStatusView.text = "安全模式：${if (safeOn) "开启" else "关闭"} | 最新事务：$txnState | 成功冷启：${ret.successfulColdBoots} | 备份数：${ret.backups.size}"
                phoneInjEnabled = piEnabled
                phoneInjToggleBtn.text = if (piEnabled) "暂停封存" else "启用封存"
                phoneInjStatusView.text = "计划条目：$piCount | 计划开关：${if (piEnabled) "开启" else "暂停"} | 生效：${if (piActive) "已封存" else if (piSuppressed) "安全模式已解除" else "未生效"}"
                cloneStatusView.text = "状态：$cloneStatus | 闭包文件：$cloneFiles | 缺依赖：$cloneMiss | 拒读入口：$cloneDenied\n$cloneSummary"
                issuePrefillBtn.isEnabled = !diagLeakBlocked
                shareBundleBtn.isEnabled = !diagLeakBlocked
                val gateText = if (diagLeakBlocked) " | 泄密拦截：已禁用外发" else ""
                diagStatusView.text = "提交：$diagSha | 导出包数：$diagCnt | 最新指纹：$diagFp$gateText"
                renderProfiles(loaded)
                renderModules(mods)
                renderBackups(ret.backups)
            }
        }
    }

    private fun applyPolicy(next: KsuRepository.KsuPolicy) {
        worker.execute {
            val res = KsuRepository.saveAndSync(this@KsuConsoleActivity, next)
            val (rc, body) = KsuRepository.fetchStatus(this@KsuConsoleActivity)
            ui.post {
                if (isDestroyed) return@post
                msgView.text = res.message
                if (res.ok) currentPolicy = next
                suppressSwitch = true
                legacySwitch.isChecked = currentPolicy.legacyPrctl
                suppressSwitch = false
                statusView.text = if (rc == 0) {
                    "ctl 状态 (rc=0):\n$body"
                } else {
                    "ctl 状态不可用 (rc=$rc): $body"
                }
                renderProfiles(currentPolicy)
            }
        }
    }

    private fun renderProfiles(policy: KsuRepository.KsuPolicy) {
        profileList.removeAllViews()
        if (policy.profiles.isEmpty()) {
            profileList.addView(TextView(this).apply {
                text = "暂无策略条目（默认全部 UID 拒绝）"
                setTextColor(Color.GRAY)
            })
            return
        }
        for (p in policy.profiles) {
            val row = LinearLayout(this).apply {
                orientation = LinearLayout.VERTICAL
                setBackgroundColor(Color.rgb(0xf5, 0xf5, 0xf5))
                setPadding(12, 10, 12, 10)
            }
            val label = TextView(this).apply {
                text = "UID ${p.uid}  ${p.packageName.ifEmpty { "(unnamed)" }}"
                setTypeface(typeface, Typeface.BOLD)
            }
            val controls = LinearLayout(this).apply { orientation = LinearLayout.HORIZONTAL }
            val suSw = Switch(this).apply {
                text = "SU "
                isChecked = (p.flags and KsuRepository.FLAG_ALLOW_SU) != 0
                setOnCheckedChangeListener { _, on ->
                    val nf = if (on) (p.flags or KsuRepository.FLAG_ALLOW_SU)
                    else (p.flags and KsuRepository.FLAG_ALLOW_SU.inv())
                    val updated = currentPolicy.profiles.map { if (it.uid == p.uid) it.copy(flags = nf) else it }
                    applyPolicy(currentPolicy.copy(profiles = updated))
                }
            }
            val umntSw = Switch(this).apply {
                text = "Umount "
                isChecked = (p.flags and KsuRepository.FLAG_UMOUNT_MODULES) != 0
                setOnCheckedChangeListener { _, on ->
                    val nf = if (on) (p.flags or KsuRepository.FLAG_UMOUNT_MODULES)
                    else (p.flags and KsuRepository.FLAG_UMOUNT_MODULES.inv())
                    val updated = currentPolicy.profiles.map { if (it.uid == p.uid) it.copy(flags = nf) else it }
                    applyPolicy(currentPolicy.copy(profiles = updated))
                }
            }
            val delBtn = Button(this).apply {
                text = "删除"
                setOnClickListener {
                    val updated = currentPolicy.profiles.filterNot { it.uid == p.uid }
                    applyPolicy(currentPolicy.copy(profiles = updated))
                }
            }
            controls.addView(suSw)
            controls.addView(umntSw)
            controls.addView(delBtn)
            row.addView(label)
            row.addView(controls)
            profileList.addView(row, LinearLayout.LayoutParams(MATCH_PARENT, WRAP_CONTENT).apply {
                setMargins(0, 0, 0, 8)
            })
        }
    }

    private fun renderModules(modules: List<ModuleInstaller.ModuleInfo>) {
        moduleList.removeAllViews()
        if (modules.isEmpty()) {
            moduleList.addView(TextView(this).apply {
                text = "暂无已安装模块"
                setTextColor(Color.GRAY)
            })
            return
        }
        for (m in modules) {
            val row = LinearLayout(this).apply {
                orientation = LinearLayout.VERTICAL
                setBackgroundColor(Color.rgb(0xf5, 0xf5, 0xf5))
                setPadding(12, 10, 12, 10)
            }
            val label = TextView(this).apply {
                text = "${m.id} v${m.version} (${m.name})"
                setTypeface(typeface, Typeface.BOLD)
            }
            val controls = LinearLayout(this).apply { orientation = LinearLayout.HORIZONTAL }
            val enSw = Switch(this).apply {
                text = "启用 "
                isChecked = m.enabled
                setOnCheckedChangeListener { _, on ->
                    worker.execute {
                        val ok = ModuleInstaller.setEnabled(this@KsuConsoleActivity, m.id, on)
                        val updated = ModuleInstaller.listModules(this@KsuConsoleActivity)
                        ui.post {
                            if (isDestroyed) return@post
                            msgView.text = if (ok) "${m.id} 已${if (on) "启用" else "停用"}" else "${m.id} 切换失败"
                            renderModules(updated)
                        }
                    }
                }
            }
            val rmBtn = Button(this).apply {
                text = "卸载"
                setOnClickListener {
                    worker.execute {
                        val ok = ModuleInstaller.uninstall(this@KsuConsoleActivity, m.id)
                        val updated = ModuleInstaller.listModules(this@KsuConsoleActivity)
                        ui.post {
                            if (isDestroyed) return@post
                            msgView.text = if (ok) "${m.id} 已卸载" else "${m.id} 卸载失败"
                            renderModules(updated)
                        }
                    }
                }
            }
            controls.addView(enSw)
            controls.addView(rmBtn)
            row.addView(label)
            row.addView(controls)
            moduleList.addView(row, LinearLayout.LayoutParams(MATCH_PARENT, WRAP_CONTENT).apply {
                setMargins(0, 0, 0, 8)
            })
        }
    }

    private fun renderBackups(backups: List<io.github.shtouq.phantomcore.RecoveryManager.BackupInfo>) {
        backupList.removeAllViews()
        if (backups.isEmpty()) {
            backupList.addView(TextView(this).apply {
                text = "暂无回滚快照"
                setTextColor(Color.GRAY)
            })
            return
        }
        for (b in backups) {
            val row = LinearLayout(this).apply {
                orientation = LinearLayout.HORIZONTAL
                setBackgroundColor(Color.rgb(0xf5, 0xf5, 0xf5))
                setPadding(12, 8, 12, 8)
            }
            val label = TextView(this).apply {
                text = "${b.snapshotId} (${b.kind}) ${if (b.pinnedByUser) "[已置顶]" else ""}"
                textSize = 11f
            }
            val pinBtn = Button(this).apply {
                text = if (b.pinnedByUser) "取消置顶" else "置顶"
                setOnClickListener {
                    worker.execute {
                        val next = !b.pinnedByUser
                        io.github.shtouq.phantomcore.RecoveryManager.setBackupPinned(
                            this@KsuConsoleActivity, b.snapshotId, next
                        )
                        ui.post {
                            if (isDestroyed) return@post
                            msgView.text = "${b.snapshotId} ${if (next) "已置顶保护" else "已取消置顶"}"
                            refreshAll()
                        }
                    }
                }
            }
            row.addView(label, LinearLayout.LayoutParams(0, WRAP_CONTENT, 1f))
            row.addView(pinBtn)
            backupList.addView(row, LinearLayout.LayoutParams(MATCH_PARENT, WRAP_CONTENT).apply {
                setMargins(0, 0, 0, 6)
            })
        }
    }
}
