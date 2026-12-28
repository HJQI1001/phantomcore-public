package io.github.shtouq.phantomcore.bridge

import android.content.Context
import android.text.InputType
import android.util.AttributeSet
import android.view.View
import android.view.inputmethod.BaseInputConnection
import android.view.inputmethod.EditorInfo
import android.view.inputmethod.InputConnection
import android.view.inputmethod.InputMethodManager
import io.github.shtouq.phantomcore.CtlClient

/**
 * GuestImeBridgeView —— 宿主中文输入法桥接视图（纯 Android SDK BaseInputConnection）。
 * 将组合态、提交态、删词、选区与回车动作经 libphantom_jni 转发至 :hw_bridge 的 PC_CH_IME=5 通道。
 * 隐私约束：绝不在本地日志或磁盘记录用户输入明文。
 */
class GuestImeBridgeView @JvmOverloads constructor(
    context: Context,
    attrs: AttributeSet? = null
) : View(context, attrs) {

    companion object {
        const val OP_COMPOSING = 1
        const val OP_COMMIT = 2
        const val OP_DELETE = 3
        const val OP_SELECTION = 4
        const val OP_ACTION = 5
        const val MAX_TEXT_BYTES = 4096 /* PC_ALLOW: IME 单次提交文本上限，与页大小无关 */

        @JvmStatic external fun nativeSendImeEvent(
            filesDir: String,
            sessionId: Int,
            op: Int,
            selStart: Int,
            selEnd: Int,
            actionId: Int,
            textBytes: ByteArray?
        ): Int

        @JvmStatic external fun nativeCloseIme()

        /** 直接发送原始 IME 字节帧（供服务端端到端校验 UTF-8/NUL/超长负例） */
        fun sendRawEvent(
            ctx: Context,
            sessionId: Int,
            op: Int,
            selStart: Int,
            selEnd: Int,
            actionId: Int,
            textBytes: ByteArray?
        ): Int {
            if (!CtlClient.loaded) return -1
            return try {
                nativeSendImeEvent(ctx.filesDir.absolutePath, sessionId, op, selStart, selEnd, actionId, textBytes)
            } catch (_: Throwable) {
                -1
            }
        }

        /** 主动关闭主进程到 :hw_bridge 的 IME 长连接，归还 FD */
        fun closeConnection() {
            if (!CtlClient.loaded) return
            try { nativeCloseIme() } catch (_: Throwable) {}
        }
    }

    @Volatile var sessionId: Int = 0
    @Volatile var lastStatusCode: Int = 0
        private set

    init {
        isFocusable = true
        isFocusableInTouchMode = true
    }

    override fun onCheckIsTextEditor(): Boolean = true

    override fun onCreateInputConnection(outAttrs: EditorInfo): InputConnection {
        outAttrs.inputType = InputType.TYPE_CLASS_TEXT or InputType.TYPE_TEXT_FLAG_MULTI_LINE
        outAttrs.imeOptions = EditorInfo.IME_FLAG_NO_EXTRACT_UI or EditorInfo.IME_ACTION_SEND
        return object : BaseInputConnection(this, true) {
            private fun dispatch(op: Int, selStart: Int, selEnd: Int, actionId: Int, text: CharSequence?): Boolean {
                val bytes = text?.toString()?.toByteArray(Charsets.UTF_8)
                val rc = sendRawEvent(context, sessionId, op, selStart, selEnd, actionId, bytes)
                lastStatusCode = rc
                return rc == 0
            }

            override fun setComposingText(text: CharSequence?, newCursorPosition: Int): Boolean {
                return dispatch(OP_COMPOSING, newCursorPosition, newCursorPosition, 0, text ?: "")
            }

            override fun commitText(text: CharSequence?, newCursorPosition: Int): Boolean {
                return dispatch(OP_COMMIT, newCursorPosition, newCursorPosition, 0, text ?: "")
            }

            override fun finishComposingText(): Boolean {
                return true
            }

            override fun deleteSurroundingText(beforeLength: Int, afterLength: Int): Boolean {
                val b = beforeLength.coerceAtLeast(0)
                val a = afterLength.coerceAtLeast(0)
                return dispatch(OP_DELETE, b, a, 0, null)
            }

            override fun setSelection(start: Int, end: Int): Boolean {
                val s = start.coerceAtLeast(0)
                val e = end.coerceAtLeast(0)
                return dispatch(OP_SELECTION, s, e, 0, null)
            }

            override fun performEditorAction(editorAction: Int): Boolean {
                return dispatch(OP_ACTION, 0, 0, editorAction, null)
            }
        }
    }

    /** 主动请求焦点并呼出宿主系统输入法面板 */
    fun showSoftKeyboard(): Boolean {
        requestFocus()
        val imm = context.getSystemService(InputMethodManager::class.java) ?: return false
        return imm.showSoftInput(this, InputMethodManager.SHOW_IMPLICIT)
    }
}
