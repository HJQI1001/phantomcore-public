package io.github.shtouq.phantomcore.probe

import android.app.AppComponentFactory
import android.app.Application

/**
 * PhantomAppComponentFactory —— 为隔离探测进程 :gpu_probe 返回轻量空 Application，
 * 避免挂载主进程初始化逻辑并缩短冷启耗时（M3-0a / PHASE3_ARCH.md §4.1）。
 */
class PhantomAppComponentFactory : AppComponentFactory() {
    companion object {
        @Volatile
        var isEmptyProbeApp: Boolean = false
            private set
    }

    override fun instantiateApplication(cl: ClassLoader, className: String): Application {
        val procName = try {
            Application.getProcessName() ?: ""
        } catch (_: Throwable) {
            ""
        }
        return if (procName.endsWith(":gpu_probe")) {
            isEmptyProbeApp = true
            Application()
        } else {
            super.instantiateApplication(cl, className)
        }
    }
}
