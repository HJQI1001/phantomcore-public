package io.github.shtouq.phantomcore.probe

import android.content.Context
import android.util.Log
import org.json.JSONObject
import java.io.File
import java.util.regex.Pattern

/**
 * QuirksMatcher —— 解析声明式 profiles/device-quirks.json 并匹配宿主机怪癖规则（M3-0a）。
 * 仅在 debuggable 构建下允许额外读取 files/run/test.quirks.json 用于真机规则命中验证。
 */
object QuirksMatcher {
    private const val TAG = "PC_QUIRKS"
    private const val SCHEMA = "pc-device-quirks-v1"
    private const val ASSET_NAME = "device-quirks.json"
    private val ALLOWED_ACTIONS = setOf(
        "FORCE_SAFE_BACKEND",
        "FORCE_GLES_TRANSLATE",
        "DISABLE_HIGH_REFRESH"
    )

    data class Rule(
        val ruleId: String,
        val matchKernelPrefix: String,
        val matchSocRegex: String,
        val matchGlRendererRegex: String,
        val action: String,
        val userNoticeKey: String
    )

    data class MatchResult(
        val matched: Boolean,
        val ruleId: String = "",
        val action: String = "",
        val userNoticeKey: String = "",
        val source: String = ""
    )

    /** 从 JSON 文本解析规则列表；拒绝缺少合法匹配条件或未知 action 的条目 */
    fun parseRulesJson(jsonText: String): List<Rule> {
        val out = mutableListOf<Rule>()
        val root = try {
            JSONObject(jsonText)
        } catch (t: Throwable) {
            Log.w(TAG, "invalid quirks json", t)
            return out
        }
        if (root.optString("schema", "") != SCHEMA) {
            Log.w(TAG, "unexpected quirks schema: ${root.optString("schema", "")}")
            return out
        }
        val arr = root.optJSONArray("rules") ?: return out
        for (i in 0 until arr.length()) {
            val obj = arr.optJSONObject(i) ?: continue
            val ruleId = obj.optString("rule_id", "").trim()
            val action = obj.optString("action", "").trim()
            val kp = obj.optString("match_kernel_prefix", "").trim()
            val sr = obj.optString("match_soc_regex", "").trim()
            val gr = obj.optString("match_gl_renderer_regex", "").trim()
            val notice = obj.optString("user_notice_key", "").trim()
            if (ruleId.isEmpty() || action !in ALLOWED_ACTIONS) continue
            // 至少需要一个非空匹配条件，避免误伤全部机型
            if (kp.isEmpty() && sr.isEmpty() && gr.isEmpty()) continue
            out.add(Rule(ruleId, kp, sr, gr, action, notice))
        }
        return out
    }

    /** 读取内置 assets/device-quirks.json；debuggable 下若存在 test.quirks.json 则优先叠加 */
    fun loadRules(context: Context, isDebuggable: Boolean): Pair<List<Rule>, String> {
        if (isDebuggable) {
            val testFile = File(context.filesDir, "run/test.quirks.json")
            if (testFile.isFile) {
                return try {
                    val parsed = parseRulesJson(testFile.readText())
                    if (parsed.isNotEmpty()) Pair(parsed, "test.quirks.json")
                    else Pair(loadAssetRules(context), "assets/$ASSET_NAME")
                } catch (t: Throwable) {
                    Log.w(TAG, "failed reading test.quirks.json", t)
                    Pair(loadAssetRules(context), "assets/$ASSET_NAME")
                }
            }
        }
        return Pair(loadAssetRules(context), "assets/$ASSET_NAME")
    }

    private fun loadAssetRules(context: Context): List<Rule> = try {
        context.assets.open(ASSET_NAME).bufferedReader().use { parseRulesJson(it.readText()) }
    } catch (t: Throwable) {
        Log.w(TAG, "failed reading assets/$ASSET_NAME", t)
        emptyList()
    }

    /** 纯函数匹配：所有非空条件均命中才视为匹配成功 */
    fun match(
        rules: List<Rule>,
        kernelRelease: String,
        socModel: String,
        glRenderer: String,
        source: String = ""
    ): MatchResult {
        for (rule in rules) {
            if (rule.matchKernelPrefix.isNotEmpty() && !kernelRelease.startsWith(rule.matchKernelPrefix)) {
                continue
            }
            if (rule.matchSocRegex.isNotEmpty() && !regexFind(rule.matchSocRegex, socModel)) {
                continue
            }
            if (rule.matchGlRendererRegex.isNotEmpty() && !regexFind(rule.matchGlRendererRegex, glRenderer)) {
                continue
            }
            return MatchResult(
                matched = true,
                ruleId = rule.ruleId,
                action = rule.action,
                userNoticeKey = rule.userNoticeKey,
                source = source
            )
        }
        return MatchResult(matched = false)
    }

    private fun regexFind(expr: String, target: String): Boolean = try {
        Pattern.compile(expr).matcher(target).find()
    } catch (t: Throwable) {
        Log.w(TAG, "invalid quirk regex: $expr", t)
        false
    }
}
