/* PhantomCore Phase 4 (M4-2a): 宿主主进程中文输入法事件转发至 :hw_bridge（PC_CH_IME = 5）
 * 隐私红线：绝不打印或落盘用户输入字节；超长（>PC_IME_MAX_TEXT_BYTES）本地直接拒收。
 */
#include <jni.h>
#include <errno.h>
#include <pthread.h>
#include <stdio.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/un.h>
#include <unistd.h>
#include "pc/pc_hw.h"

static pthread_mutex_t g_ime_lock = PTHREAD_MUTEX_INITIALIZER;
static int g_ime_fd = -1;
static uint32_t g_ime_seq = 1u;
static char g_ime_files[256];

static void close_ime_sock_locked(void) {
    if (g_ime_fd >= 0) {
        close(g_ime_fd);
        g_ime_fd = -1;
    }
}

static int ensure_ime_sock_locked(const char *files) {
    if (!files || !files[0]) return -1;
    if (g_ime_fd >= 0 && strcmp(g_ime_files, files) == 0) return g_ime_fd;
    close_ime_sock_locked();

    char path[320];
    snprintf(path, sizeof path, "%s/run/gs/" PC_POLY_SOCK_HW, files);
    int fd = socket(AF_UNIX, SOCK_SEQPACKET | SOCK_CLOEXEC, 0);
    if (fd < 0) return -1;
    struct sockaddr_un sa;
    memset(&sa, 0, sizeof sa);
    sa.sun_family = AF_UNIX;
    if (strlen(path) >= sizeof sa.sun_path) {
        close(fd);
        return -1;
    }
    strncpy(sa.sun_path, path, sizeof sa.sun_path - 1);
    if (connect(fd, (struct sockaddr *)&sa, sizeof sa) != 0) {
        close(fd);
        return -1;
    }

    pc_hw_hdr_t h;
    memset(&h, 0, sizeof h);
    h.magic = PC_HW_MAGIC;
    h.version = PC_HW_VERSION;
    h.type = PC_HW_OPEN;
    h.channel = PC_CH_IME;
    h.seq = g_ime_seq++;
    h.len = sizeof(pc_ime_open_t);
    pc_ime_open_t req = { PC_IME_ROLE_SOURCE, 0u };
    struct iovec iov[2] = { { &h, sizeof h }, { &req, sizeof req } };
    struct msghdr msg;
    memset(&msg, 0, sizeof msg);
    msg.msg_iov = iov;
    msg.msg_iovlen = 2;
    if (sendmsg(fd, &msg, MSG_NOSIGNAL) < (ssize_t)sizeof h) {
        close(fd);
        return -1;
    }

    pc_hw_hdr_t rh;
    uint8_t rbuf[64];
    struct iovec riov[2] = { { &rh, sizeof rh }, { rbuf, sizeof rbuf } };
    memset(&msg, 0, sizeof msg);
    msg.msg_iov = riov;
    msg.msg_iovlen = 2;
    if (recvmsg(fd, &msg, 0) < (ssize_t)sizeof rh ||
        pc_hw_validate_hdr(&rh) != PC_HW_OK ||
        rh.type != PC_HW_OPENED) {
        close(fd);
        return -1;
    }

    snprintf(g_ime_files, sizeof g_ime_files, "%s", files);
    g_ime_fd = fd;
    return fd;
}

static int send_ime_once_locked(int fd, const pc_ime_event_t *ev, const uint8_t *text, uint32_t text_len) {
    pc_hw_hdr_t h;
    memset(&h, 0, sizeof h);
    h.magic = PC_HW_MAGIC;
    h.version = PC_HW_VERSION;
    h.type = PC_IME_EVENT;
    h.channel = PC_CH_IME;
    h.seq = g_ime_seq++;
    h.len = (uint32_t)sizeof(*ev) + text_len;

    struct iovec iov[3];
    iov[0].iov_base = &h;
    iov[0].iov_len = sizeof h;
    iov[1].iov_base = (void *)ev;
    iov[1].iov_len = sizeof *ev;
    size_t niov = 2;
    if (text && text_len > 0u) {
        iov[2].iov_base = (void *)text;
        iov[2].iov_len = text_len;
        niov = 3;
    }

    struct msghdr msg;
    memset(&msg, 0, sizeof msg);
    msg.msg_iov = iov;
    msg.msg_iovlen = niov;
    if (sendmsg(fd, &msg, MSG_NOSIGNAL) != (ssize_t)(sizeof h + h.len)) {
        return PC_HW_E_PEER_GONE;
    }

    pc_hw_hdr_t rh;
    pc_ime_ack_t ack;
    memset(&ack, 0, sizeof ack);
    struct iovec riov[2] = { { &rh, sizeof rh }, { &ack, sizeof ack } };
    memset(&msg, 0, sizeof msg);
    msg.msg_iov = riov;
    msg.msg_iovlen = 2;
    ssize_t rn = recvmsg(fd, &msg, 0);
    if (rn < (ssize_t)sizeof rh || pc_hw_validate_hdr(&rh) != PC_HW_OK) {
        return PC_HW_E_PEER_GONE;
    }
    if (rh.type == PC_IME_ACK) {
        return rh.status;
    }
    return PC_HW_E_PROTO;
}

JNIEXPORT jint JNICALL
Java_io_github_shtouq_phantomcore_bridge_GuestImeBridgeView_nativeSendImeEvent(
    JNIEnv *env, jclass cls, jstring jfilesDir,
    jint sessionId, jint op, jint selStart, jint selEnd, jint actionId,
    jbyteArray jtextBytes) {
    (void)cls;
    if (!jfilesDir) return PC_HW_E_PROTO;

    uint32_t text_len = 0u;
    if (jtextBytes) {
        jsize raw_len = (*env)->GetArrayLength(env, jtextBytes);
        if (raw_len < 0) return PC_HW_E_SIZE;
        text_len = (uint32_t)raw_len;
    }
    /* 超出协议上限时本地立即拒收，避免分配超大缓冲或发送超界帧 */
    if (text_len > PC_IME_MAX_TEXT_BYTES) {
        return PC_HW_E_SIZE;
    }

    uint8_t text_buf[PC_IME_MAX_TEXT_BYTES];
    if (text_len > 0u) {
        (*env)->GetByteArrayRegion(env, jtextBytes, 0, (jsize)text_len, (jbyte *)text_buf);
    }

    const char *files = (*env)->GetStringUTFChars(env, jfilesDir, NULL);
    if (!files) {
        if (text_len > 0u) memset(text_buf, 0, text_len);
        return PC_HW_E_NOMEM;
    }

    pc_ime_event_t ev;
    memset(&ev, 0, sizeof ev);
    ev.session_id = sessionId >= 0 ? (uint32_t)sessionId : 0u;
    ev.op = (uint16_t)op;
    ev.flags = 0u;
    ev.sel_start = (int32_t)selStart;
    ev.sel_end = (int32_t)selEnd;
    ev.text_len = text_len;
    ev.action_id = actionId >= 0 ? (uint32_t)actionId : 0u;

    int rc = PC_HW_E_PEER_GONE;
    pthread_mutex_lock(&g_ime_lock);
    int fd = ensure_ime_sock_locked(files);
    if (fd >= 0) {
        rc = send_ime_once_locked(fd, &ev, text_buf, text_len);
        if (rc == PC_HW_E_PEER_GONE) {
            close_ime_sock_locked();
            fd = ensure_ime_sock_locked(files);
            if (fd >= 0) {
                rc = send_ime_once_locked(fd, &ev, text_buf, text_len);
                if (rc == PC_HW_E_PEER_GONE) close_ime_sock_locked();
            }
        }
    }
    pthread_mutex_unlock(&g_ime_lock);

    if (text_len > 0u) memset(text_buf, 0, text_len);
    (*env)->ReleaseStringUTFChars(env, jfilesDir, files);
    return rc;
}

JNIEXPORT void JNICALL
Java_io_github_shtouq_phantomcore_bridge_GuestImeBridgeView_nativeCloseIme(
    JNIEnv *env, jclass cls) {
    (void)env;
    (void)cls;
    pthread_mutex_lock(&g_ime_lock);
    close_ime_sock_locked();
    pthread_mutex_unlock(&g_ime_lock);
}
