/* PhantomCore JNI: ctl.sock 客户端。
 * 提供 nativeCtl(filesDir, cmd, payload) -> 应答字符串；nativeGetFbFd 取 fb memfd。 */
#include <jni.h>
#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/un.h>
#include <unistd.h>
#include "pc/pc_ctl.h"
#include "pc_common.h"

static int ctl_connect(const char *files) {
    char path[512];
    snprintf(path, sizeof path, "%s/run/" PC_POLY_SOCK_CTL, files);
    int fd = socket(AF_UNIX, SOCK_SEQPACKET | SOCK_CLOEXEC, 0);
    if (fd < 0) return -1;
    struct sockaddr_un sa;
    memset(&sa, 0, sizeof sa);
    sa.sun_family = AF_UNIX;
    snprintf(sa.sun_path, sizeof sa.sun_path, "%s", path);
    if (connect(fd, (struct sockaddr *)&sa, sizeof sa) != 0) { close(fd); return -1; }
    return fd;
}

static const char *jstr(JNIEnv *env, jstring s) { return s ? (*env)->GetStringUTFChars(env, s, 0) : 0; }
static void jrel(JNIEnv *env, jstring s, const char *c) { if (s && c) (*env)->ReleaseStringUTFChars(env, s, c); }

/* 返回 "status\n<payload>" */
JNIEXPORT jstring JNICALL
Java_io_github_shtouq_phantomcore_CtlClient_nativeCtl(JNIEnv *env, jclass cls, jstring jfiles, jint cmd, jstring jpayload) {
    (void)cls;
    const char *files = jstr(env, jfiles);
    const char *payload = jstr(env, jpayload);
    char out[70000];
    int fd = ctl_connect(files);
    if (fd < 0) {
        jrel(env, jfiles, files); jrel(env, jpayload, payload);
        return (*env)->NewStringUTF(env, "-1\nctl socket unavailable");
    }
    size_t plen = payload ? strlen(payload) : 0;
    pc_ctl_send(fd, (uint16_t)cmd, 0, payload, (uint32_t)plen, 0, 0);
    static char buf[65536];
    pc_ctl_hdr_t h;
    int n = pc_ctl_recv(fd, &h, buf, sizeof buf - 1, 0, 0);
    close(fd);
    if (n < 0) snprintf(out, sizeof out, "-1\nno response");
    else { buf[n] = 0; snprintf(out, sizeof out, "%d\n%s", h.status, buf); }
    jrel(env, jfiles, files); jrel(env, jpayload, payload);
    return (*env)->NewStringUTF(env, out);
}

/* 取 fb memfd，失败返回 -1。fd 所有权交给调用方。 */
JNIEXPORT jint JNICALL
Java_io_github_shtouq_phantomcore_CtlClient_nativeGetFbFd(JNIEnv *env, jclass cls, jstring jfiles) {
    (void)cls;
    const char *files = jstr(env, jfiles);
    int fd = ctl_connect(files);
    jrel(env, jfiles, files);
    if (fd < 0) return -1;
    pc_ctl_send(fd, PC_CTL_GET_FB, 0, 0, 0, 0, 0);
    pc_ctl_hdr_t h;
    int fds[4];
    uint32_t nf = 0;
    char buf[64];
    int n = pc_ctl_recv(fd, &h, buf, sizeof buf, fds, &nf);
    close(fd);
    if (n < 0 || nf < 1) return -1;
    for (uint32_t i = 1; i < nf; i++) close(fds[i]);
    return fds[0];
}
