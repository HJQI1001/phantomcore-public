/* PhantomCore M2-3a: Guest Codec2 代理守护进程（注册 pc.media.c2proxy，§6.2）
 * 动态经 /dev/socket/pc_hw 向宿主 :hw_bridge 查询解码器列表，避免在 Guest 侧写死厂商名。 */
#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/un.h>
#include <unistd.h>
#include "guest_common.h"
#include "ndk_binder.h"
#include "pc/pc_hw.h"

#define PC_HW_SOCK "/dev/socket/" PC_POLY_SOCK_HW
enum { CODE_LIST_COMPONENTS = 1 };

static int query_codec_list(pc_codec_info_t out[4], uint32_t *out_count) {
    *out_count = 0;
    int fd = socket(AF_UNIX, SOCK_SEQPACKET | SOCK_CLOEXEC, 0);
    if (fd < 0) return -1;
    struct sockaddr_un sa;
    memset(&sa, 0, sizeof sa);
    sa.sun_family = AF_UNIX;
    strncpy(sa.sun_path, PC_HW_SOCK, sizeof sa.sun_path - 1);
    if (connect(fd, (struct sockaddr *)&sa, sizeof sa) != 0) {
        close(fd);
        return -1;
    }

    pc_hw_hdr_t h;
    memset(&h, 0, sizeof h);
    h.magic = PC_HW_MAGIC;
    h.version = PC_HW_VERSION;
    h.type = PC_CODEC_LIST;
    h.channel = PC_CH_CODEC;
    h.seq = 1;
    ssize_t sn = send(fd, &h, sizeof h, MSG_NOSIGNAL);
    if (sn != (ssize_t)sizeof h) {
        close(fd);
        return -1;
    }

    uint8_t buf[PC_HW_MAX_MSG];
    struct iovec iov[2] = { { &h, sizeof h }, { buf, sizeof buf } };
    struct msghdr msg;
    memset(&msg, 0, sizeof msg);
    msg.msg_iov = iov;
    msg.msg_iovlen = 2;
    ssize_t rn = recvmsg(fd, &msg, 0);
    close(fd);
    if (rn < (ssize_t)sizeof h || pc_hw_validate_hdr(&h) != PC_HW_OK || h.type != PC_CODEC_LIST_REPLY) {
        return -1;
    }
    uint32_t n = h.len / (uint32_t)sizeof(pc_codec_info_t);
    if (n > 4) n = 4;
    for (uint32_t i = 0; i < n; i++) {
        memcpy(&out[i], buf + (size_t)i * sizeof(pc_codec_info_t), sizeof(pc_codec_info_t));
    }
    *out_count = n;
    return 0;
}

static void *on_create(void *args) { return args; }
static void on_destroy(void *ud) { (void)ud; }

static binder_status_t on_transact(AIBinder *b, transaction_code_t code, const AParcel *in, AParcel *out) {
    (void)b;
    (void)in;
    if (code == CODE_LIST_COMPONENTS) {
        pc_codec_info_t list[4];
        uint32_t count = 0;
        if (query_codec_list(list, &count) != 0) return STATUS_DEAD_OBJECT;
        return g_ndk.writeUint32(out, count);
    }
    return STATUS_UNKNOWN_TRANSACTION;
}

static binder_status_t on_dump(AIBinder *b, int fd, const char **args, uint32_t nargs) {
    (void)b;
    (void)args;
    (void)nargs;
    pc_codec_info_t list[4];
    uint32_t count = 0;
    char buf[1024];
    if (query_codec_list(list, &count) != 0) {
        int n = snprintf(buf, sizeof buf, "pc.media.c2proxy: pc_hw unavailable\n");
        (void)!write(fd, buf, (size_t)n);
        return STATUS_OK;
    }
    int off = snprintf(buf, sizeof buf, "pc.media.c2proxy components=%u\n", count);
    for (uint32_t i = 0; i < count && off > 0 && (size_t)off < sizeof buf; i++) {
        off += snprintf(buf + off, sizeof buf - (size_t)off,
                        "  %s host=%s mime=%s hardware=%u max=%ux%u\n",
                        list[i].name, list[i].host_name,
                        list[i].mime == PC_MIME_HEVC ? "video/hevc" : "video/avc",
                        list[i].hardware, list[i].max_width, list[i].max_height);
    }
    if (off > 0) {
        size_t wlen = (size_t)off < sizeof buf ? (size_t)off : sizeof buf - 1;
        (void)!write(fd, buf, wlen);
    }
    return STATUS_OK;
}

int main(void) {
    if (ndk_load() != 0) return 1;
    AIBinder_Class *cls = g_ndk.Class_define(
        "io.github.shtouq.phantomcore.C2Proxy", on_create, on_destroy, on_transact);
    if (!cls) {
        fprintf(stderr, "pc_codecd: class define failed\n");
        return 1;
    }
    g_ndk.Class_setOnDump(cls, on_dump);
    AIBinder *svc = g_ndk.new_(cls, 0);
    g_ndk.setMaxThreads(4);
    binder_status_t st = g_ndk.addService(svc, "pc.media.c2proxy");
    printf("pc_codecd: addService pc.media.c2proxy status=%d\n", st);
    fflush(stdout);
    if (st != STATUS_OK) return 1;
    g_ndk.joinThreadPool();
    return 0;
}
