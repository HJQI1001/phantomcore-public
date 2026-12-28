package io.github.shtouq.phantomcore

/**
 * CtlClient —— 通过 libphantom_jni 访问监督进程的 ctl.sock。
 * nativeCtl 返回 "status\n<payload>"。
 */
object CtlClient {
    const val CMD_START = 1
    const val CMD_STOP = 2
    const val CMD_STATUS = 3
    const val CMD_GET_FB = 4
    const val CMD_SH_STDIN = 5
    const val CMD_SH_STDOUT = 6
    const val CMD_VPID_DUMP = 7
    const val CMD_BINDERD_STATS = 8
    const val CMD_FDMAP_DUMP = 9
    const val CMD_KSU_SYNC = 10
    const val CMD_KSU_STATUS = 11
    const val CMD_OVL_RELOAD = 12
    const val CMD_RESETPROP = 13
    const val CMD_VMOUNT = 14
    const val CMD_APP_FREEZE = 15
    const val CMD_APP_LIFECYCLE = 16
    const val CMD_FUSION_SESSION = 17

    @Volatile
    var loaded = false
        private set

    init {
        loaded = try {
            System.loadLibrary("phantom_jni")
            true
        } catch (t: Throwable) {
            false
        }
    }

    @JvmStatic external fun nativeCtl(files: String, cmd: Int, payload: String): String
    @JvmStatic external fun nativeGetFbFd(files: String): Int

    /** 发送 ctl 命令；返回 Pair(status, payload)，库未加载或失败时 status=-1 */
    fun call(files: String, cmd: Int, payload: String = ""): Pair<Int, String> {
        if (!loaded) return Pair(-1, "libphantom_jni not loaded")
        return try {
            val r = nativeCtl(files, cmd, payload)
            val nl = r.indexOf('\n')
            if (nl < 0) Pair(r.toIntOrNull() ?: -1, "")
            else Pair(r.substring(0, nl).toIntOrNull() ?: -1, r.substring(nl + 1))
        } catch (t: Throwable) {
            Pair(-1, t.toString())
        }
    }

    fun fbFd(files: String): Int = if (loaded) try { nativeGetFbFd(files) } catch (t: Throwable) { -1 } else -1
}
