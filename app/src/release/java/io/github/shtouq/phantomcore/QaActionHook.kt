package io.github.shtouq.phantomcore

import android.app.Activity
import android.content.Context
import android.content.Intent
import java.util.concurrent.Executor

/**
 * QaActionHook（release 源集空实现，确保正式包构建期彻底剥离全部验收 Intent 钩子）。
 */
object QaActionHook {
    @Suppress("UNUSED_PARAMETER")
    fun handleIntent(app: Context, srcIntent: Intent?, worker: Executor, activity: Activity? = null) {
        // 正式版不响应任何外部验收 Intent 参数
    }
}
