// PhantomCore: App 模块（架构 1.1 节必须项）
import groovy.json.JsonSlurper
import java.security.SecureRandom
plugins {
    id("com.android.application")
}

android {
    namespace = "io.github.shtouq.phantomcore"
    compileSdk = 36
    ndkVersion = "30.0.16248370"
    defaultConfig {
        applicationId = "io.github.shtouq.phantomcore"
        minSdk = 34
        targetSdk = 34
        ndk { abiFilters += "arm64-v8a" }
        // 编译期注入 git 提交短哈希，供纯 GitHub Actions 符号化闭环定位符号包
        val gitSha = providers.gradleProperty("pc.gitSha")
            .orElse(providers.exec {
                commandLine("git", "rev-parse", "--short=12", "HEAD")
                isIgnoreExitValue = true
            }.standardOutput.asText.map { it.trim() })
            .getOrElse("")
            .lowercase()
            .let { if (Regex("^[0-9a-f]{7,40}$").matches(it)) it else "0000000" }
        buildConfigField("String", "GIT_COMMIT_SHA", "\"$gitSha\"")
        // 编译期多态种子（q5-4 = A）：支持 -Ppc.polySeed / PC_POLY_SEED，默认按提交短哈希派生确定性种子
        val rawPolySeed = providers.gradleProperty("pc.polySeed")
            .orElse(providers.environmentVariable("PC_POLY_SEED"))
            .getOrElse("")
            .trim()
        val resolvedPolySeed = when {
            rawPolySeed.isEmpty() -> "ci:$gitSha"
            rawPolySeed.equals("random", ignoreCase = true) -> {
                val rnd = ByteArray(16)
                SecureRandom().nextBytes(rnd)
                "rand:" + rnd.joinToString("") { "%02x".format(it) }
            }
            else -> rawPolySeed
        }
        val polyManifestFile = layout.buildDirectory.file("generated/poly/poly_manifest.json").get().asFile
        val polyJson = providers.exec {
            commandLine(
                "python3",
                rootProject.file("tools/gen_poly_header.py").absolutePath,
                "--seed", resolvedPolySeed,
                "--out-json", polyManifestFile.absolutePath,
                "--print-json"
            )
        }.standardOutput.asText.get()
        @Suppress("UNCHECKED_CAST")
        val polyMap = JsonSlurper().parseText(polyJson) as Map<String, Any>
        @Suppress("UNCHECKED_CAST")
        val polyMagics = polyMap["magics"] as Map<String, String>
        @Suppress("UNCHECKED_CAST")
        val polySockets = polyMap["sockets"] as Map<String, String>
        val polyFp = polyMap["fingerprint"] as String
        val polyCloakDyn = (polyMap["cloak_dynamic"] as Number).toInt()
        val polyEnvNonce = polyMap["env_nonce"] as String
        buildConfigField("String", "PC_POLY_FINGERPRINT", "\"$polyFp\"")
        buildConfigField("String", "PC_SOCK_CTL", "\"${polySockets.getValue("ctl")}\"")
        buildConfigField("String", "PC_SOCK_BINDERD", "\"${polySockets.getValue("binderd")}\"")
        buildConfigField("String", "PC_SOCK_GPU_OUT", "\"${polySockets.getValue("gpu_out")}\"")
        buildConfigField("String", "PC_SOCK_GPU", "\"${polySockets.getValue("gpu")}\"")
        buildConfigField("String", "PC_SOCK_HW", "\"${polySockets.getValue("hw")}\"")
        buildConfigField("String", "PC_ENV_NONCE", "\"$polyEnvNonce\"")
        buildConfigField("int", "PC_CLOAK_DYNAMIC", "$polyCloakDyn")
        buildConfigField("long", "PC_CTL_MAGIC", "${polyMagics.getValue("ctl")}L")
        buildConfigField("long", "PC_GPU_MAGIC", "${polyMagics.getValue("gpu")}L")
        buildConfigField("long", "PC_HW_MAGIC", "${polyMagics.getValue("hw")}L")
        buildConfigField("long", "PC_RING_MAGIC", "${polyMagics.getValue("ring")}L")
        buildConfigField("long", "PC_VPID_MAGIC", "${polyMagics.getValue("vpid")}L")
        buildConfigField("long", "PC_BW_MAGIC", "${polyMagics.getValue("bw")}L")
        buildConfigField("long", "PC_FB_MAGIC", "${polyMagics.getValue("fb")}L")
        externalNativeBuild {
            cmake {
                arguments += listOf("-DPC_POLY_SEED=$resolvedPolySeed")
            }
        }
    }
    buildFeatures {
        buildConfig = true
    }
    packaging {
        jniLibs {
            useLegacyPackaging = true   // 可执行 lib*.so 必须解压到 nativeLibraryDir
            // 默认剔除可选 gVisor systrap 后端；传 -Ppc.gvisor=true 可打包 libphantom_gvisor.so
            val enableGvisor = providers.gradleProperty("pc.gvisor")
                .map { it.equals("true", ignoreCase = true) }
                .getOrElse(false)
            if (!enableGvisor) {
                excludes += "**/libphantom_gvisor.so"
            }
        }
    }
    sourceSets["main"].assets.srcDirs("src/main/assets", "../profiles")   // 打包声明式 device-quirks.json
    externalNativeBuild { cmake { path = file("../native/CMakeLists.txt"); version = "3.31.6" } }
    buildTypes {
        getByName("debug") { isDebuggable = true }
        create("qa") {
            initWith(getByName("release"))
            isDebuggable = true   // 验收唯一使用的变体
            signingConfig = signingConfigs.getByName("debug")
            matchingFallbacks += "release"
        }
    }
    // qa 复用 debug 源集中的验收钩子，release 仅编译空实现实现构建期剥离
    sourceSets["qa"].java.directories.add("src/debug/java")
    sourceSets["qa"].kotlin.directories.add("src/debug/java")
    compileOptions {
        sourceCompatibility = JavaVersion.VERSION_17
        targetCompatibility = JavaVersion.VERSION_17
    }
}

// 构建时自动把 Guest 程序从本次 native 构建产物同步到 src/main/assets，
// 避免改了 Guest 程序却把旧 assets 打进 APK。只复制构建产物，不改其他文件。
val pcGuestPrograms = listOf(
    "guest_init", "pc_gfxdemo", "pc_testservice", "pc_bindertest", "t_exec",
    "t_syscall", "t_vpid", "pc_soak", "t_exec_static", "pc_codecd", "pc_codectest",
    "pc_audiotest", "pc_sensortest", "pc_inputtest", "pc_overlay_test", "pc_ksu_test",
    "pc_resetprop", "pc_vmount", "pc_zygisk_harness", "libpc_zygisk_sample.so", "pc_meta_test", "pc_sink_test", "pc_freeze_test", "pc_fusion_test", "pc_ime_test", "pc_bridge_test", "pc_proc_test", "pc_net_test",
)
val syncGuestAssets = tasks.register("syncGuestAssets") {
    description = "Copy freshly built guest programs into src/main/assets"
    doLast {
        val cxxRoot = layout.buildDirectory.dir("intermediates/cxx").get().asFile
        val dst = file("src/main/assets")
        dst.mkdirs()
        for (name in pcGuestPrograms) {
            // 优先取本次构建最新产出的 arm64-v8a 二进制；同一轮内优先 Debug，避免旧种子目录遮蔽新产物
            val allMatches = if (cxxRoot.exists()) cxxRoot.walkTopDown()
                .filter { it.isFile && it.name == name && it.parentFile.name == "arm64-v8a" && it.parentFile.parentFile.name == "obj" }
                .sortedByDescending { it.lastModified() }
                .toList() else emptyList()
            val found = if (allMatches.isEmpty()) null else {
                val maxTs = allMatches.first().lastModified()
                val recent = allMatches.filter { maxTs - it.lastModified() <= 5_000L }
                recent.firstOrNull { it.path.contains("/cxx/Debug/") } ?: recent.first()
            }
            if (found == null) {
                logger.warn("syncGuestAssets: 未找到构建产物 $name，保留 assets 中现有文件")
                continue
            }
            val target = File(dst, name)
            if (!target.exists() || target.length() != found.length() || !target.readBytes().contentEquals(found.readBytes())) {
                found.copyTo(target, overwrite = true)
                target.setExecutable(true, false)
                logger.lifecycle("syncGuestAssets: $name <- ${found.relativeTo(projectDir)}")
            }
        }
    }
}
// native 构建完成后、合并 assets 之前执行同步
tasks.configureEach {
    if (name.startsWith("buildCMake")) {
        finalizedBy(syncGuestAssets)
    }
    if (name.startsWith("merge") && name.endsWith("Assets")) {
        dependsOn(syncGuestAssets)
    }
}
syncGuestAssets.configure {
    // 不能匹配 externalNativeBuildClean*：clean 任务会删掉刚生成的产物
    dependsOn(tasks.matching { it.name.startsWith("buildCMake") })
}
