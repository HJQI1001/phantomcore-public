// PhantomCore: App 模块（架构 1.1 节必须项）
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
    }
    buildFeatures {
        buildConfig = true
    }
    packaging {
        jniLibs {
            useLegacyPackaging = true   // 可执行 lib*.so 必须解压到 nativeLibraryDir
            // 经 -Ppc.gvisor=false 可从 APK 完全剔除可选 gVisor systrap 后端
            val enableGvisor = providers.gradleProperty("pc.gvisor")
                .map { it.equals("true", ignoreCase = true) }
                .getOrElse(true)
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
    "pc_resetprop", "pc_vmount", "pc_zygisk_harness", "libpc_zygisk_sample.so", "pc_meta_test", "pc_sink_test", "pc_freeze_test", "pc_fusion_test", "pc_ime_test", "pc_bridge_test",
)
val syncGuestAssets = tasks.register("syncGuestAssets") {
    description = "Copy freshly built guest programs into src/main/assets"
    doLast {
        val cxxRoot = layout.buildDirectory.dir("intermediates/cxx").get().asFile
        val dst = file("src/main/assets")
        dst.mkdirs()
        for (name in pcGuestPrograms) {
            // qa 变体 isDebuggable，使用 Debug（cxx/Debug）的产物；没有时取最新的一份
            val found = if (cxxRoot.exists()) cxxRoot.walkTopDown()
                .filter { it.isFile && it.name == name && it.parentFile.name == "arm64-v8a" && it.parentFile.parentFile.name == "obj" }
                .sortedByDescending { it.lastModified() }
                .let { l -> l.firstOrNull { it.path.contains("/cxx/Debug/") } ?: l.firstOrNull() } else null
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
