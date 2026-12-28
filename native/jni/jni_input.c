/* PhantomCore M2-3d: 宿主主进程触控事件转发至 :hw_bridge 与对照日志记录（§6.5） */
#include <jni.h>
#include <errno.h>
#include <pthread.h>
#include <stdio.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/un.h>
#include <unistd.h>
#include "pc/pc_hw.h"

static pthread_mutex_t g_in_lock = PTHREAD_MUTEX_INITIALIZER;
static int g_in_fd = -1;
static char g_in_files[256];

static void close_input_sock_locked(void) {
    if (g_in_fd >= 0) {
        close(g_in_fd);
        g_in_fd = -1;
    }
}

static int ensure_input_sock_locked(const char *files) {
    if (!files || !files[0]) return -1;
    if (g_in_fd >= 0 && strcmp(g_in_files, files) == 0) return g_in_fd;
    close_input_sock_locked();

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
    h.channel = PC_CH_INPUT;
    h.seq = 1;
    h.len = sizeof(pc_input_open_t);
    pc_input_open_t req = { PC_INPUT_ROLE_SOURCE, 0 };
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
    if (recvmsg(fd, &msg, 0) < (ssize_t)sizeof rh || pc_hw_validate_hdr(&rh) != PC_HW_OK || rh.type != PC_HW_OPENED) {
        close(fd);
        return -1;
    }

    snprintf(g_in_files, sizeof g_in_files, "%s", files);
    g_in_fd = fd;
    return fd;
}

JNIEXPORT void JNICALL
Java_io_github_shtouq_phantomcore_GuestSurfaceView_nativeResetTouchLog(
    JNIEnv *env, jclass cls, jstring jfilesDir) {
    (void)cls;
    if (!jfilesDir) return;
    const char *files = (*env)->GetStringUTFChars(env, jfilesDir, NULL);
    if (!files) return;
    pthread_mutex_lock(&g_in_lock);
    close_input_sock_locked();
    char path[320];
    snprintf(path, sizeof path, "%s/diag/touch_host.csv", files);
    FILE *fp = fopen(path, "we");
    if (fp) {
        fprintf(fp, "seq,event_time_ns,action,pointer_id,x,y,view_x,view_y,view_w,view_h\n");
        fclose(fp);
    }
    pthread_mutex_unlock(&g_in_lock);
    (*env)->ReleaseStringUTFChars(env, jfilesDir, files);
}

JNIEXPORT jboolean JNICALL
Java_io_github_shtouq_phantomcore_GuestSurfaceView_nativeSendTouch(
    JNIEnv *env, jclass cls, jstring jfilesDir,
    jlong seq, jlong eventTimeNs, jint action, jint pointerId,
    jint gx, jint gy, jfloat vx, jfloat vy, jint vw, jint vh) {
    (void)cls;
    if (!jfilesDir) return JNI_FALSE;
    const char *files = (*env)->GetStringUTFChars(env, jfilesDir, NULL);
    if (!files) return JNI_FALSE;

    pc_touch_event_t ev;
    memset(&ev, 0, sizeof ev);
    ev.seq = (uint64_t)seq;
    ev.event_time_ns = (int64_t)eventTimeNs;
    ev.action = (uint32_t)action;
    ev.pointer_id = (uint32_t)pointerId;
    ev.x = (int32_t)gx;
    ev.y = (int32_t)gy;
    ev.view_x = (float)vx;
    ev.view_y = (float)vy;
    ev.view_w = vw > 0 ? (uint32_t)vw : 0u;
    ev.view_h = vh > 0 ? (uint32_t)vh : 0u;

    int ok = 0;
    pthread_mutex_lock(&g_in_lock);
    int fd = ensure_input_sock_locked(files);
    if (fd >= 0) {
        pc_hw_hdr_t h;
        memset(&h, 0, sizeof h);
        h.magic = PC_HW_MAGIC;
        h.version = PC_HW_VERSION;
        h.type = PC_INPUT_EVENT;
        h.channel = PC_CH_INPUT;
        h.seq = (uint32_t)(ev.seq & 0xffffffffu);
        h.len = sizeof ev;
        struct iovec iov[2] = { { &h, sizeof h }, { &ev, sizeof ev } };
        struct msghdr msg;
        memset(&msg, 0, sizeof msg);
        msg.msg_iov = iov;
        msg.msg_iovlen = 2;
        if (sendmsg(fd, &msg, MSG_NOSIGNAL) == (ssize_t)(sizeof h + sizeof ev)) {
            ok = 1;
        } else {
            close_input_sock_locked();
        }
    }
    if (ok) {
        char csv_path[320];
        snprintf(csv_path, sizeof csv_path, "%s/diag/touch_host.csv", files);
        FILE *fp = fopen(csv_path, "ae");
        if (fp) {
            if (fseek(fp, 0, SEEK_END) == 0 && ftell(fp) == 0) {
                fprintf(fp, "seq,event_time_ns,action,pointer_id,x,y,view_x,view_y,view_w,view_h\n");
            }
            fprintf(fp, "%llu,%lld,%u,%u,%d,%d,%.3f,%.3f,%u,%u\n",
                    (unsigned long long)ev.seq, (long long)ev.event_time_ns,
                    ev.action, ev.pointer_id, ev.x, ev.y,
                    (double)ev.view_x, (double)ev.view_y, ev.view_w, ev.view_h);
            fclose(fp);
        }
    }
    pthread_mutex_unlock(&g_in_lock);
    (*env)->ReleaseStringUTFChars(env, jfilesDir, files);
    return ok ? JNI_TRUE : JNI_FALSE;
}
