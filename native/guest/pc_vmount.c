/* PhantomCore M3-1c: Guest 侧虚拟 bind 垫片 CLI（纯白名单参数 -> KSU FD -> overlay.cfg，零宿主挂载） */
#define _GNU_SOURCE
#include <errno.h>
#include <stdio.h>
#include <string.h>
#include <sys/ioctl.h>
#include <sys/syscall.h>
#include <unistd.h>
#include "pc/pc_ksu.h"
#include "pc/pc_overlay.h"

static int open_ksu_fd(void) {
    int kfd = -1;
    long r = syscall(__NR_reboot, (long)PC_KSU_SUPER_MAGIC1, (long)PC_KSU_SUPER_MAGIC2,
                     (long)PC_KSU_REBOOT_GET_FD, &kfd);
    if (r != 0 || kfd < 0) return -1;
    return kfd;
}

static void usage(void) {
    fprintf(stderr,
            "usage:\n"
            "  pc_vmount --bind <src> <dst>\n"
            "  pc_vmount -B <src> <dst>\n"
            "  pc_vmount -o bind <src> <dst>\n"
            "  pc_vmount --unbind <dst>\n"
            "  pc_vmount -U <dst>\n"
            "  pc_vmount --list | -l\n");
}

int main(int argc, char **argv) {
    pc_ksu_vmount_req_t req;
    memset(&req, 0, sizeof(req));
    if (argc == 2 && (strcmp(argv[1], "--list") == 0 || strcmp(argv[1], "-l") == 0)) {
        req.op = PC_KSU_VMOUNT_OP_LIST;
    } else if (argc == 4 && (strcmp(argv[1], "--bind") == 0 || strcmp(argv[1], "-B") == 0)) {
        req.op = PC_KSU_VMOUNT_OP_BIND;
        snprintf(req.src, sizeof(req.src), "%s", argv[2]);
        snprintf(req.dst, sizeof(req.dst), "%s", argv[3]);
    } else if (argc == 5 && strcmp(argv[1], "-o") == 0 && strcmp(argv[2], "bind") == 0) {
        req.op = PC_KSU_VMOUNT_OP_BIND;
        snprintf(req.src, sizeof(req.src), "%s", argv[3]);
        snprintf(req.dst, sizeof(req.dst), "%s", argv[4]);
    } else if (argc == 3 && (strcmp(argv[1], "--unbind") == 0 || strcmp(argv[1], "-U") == 0)) {
        req.op = PC_KSU_VMOUNT_OP_UNBIND;
        snprintf(req.dst, sizeof(req.dst), "%s", argv[2]);
    } else {
        fprintf(stderr, "pc_vmount: rejected unsupported arguments\n");
        usage();
        return 2;
    }

    if (req.op == PC_KSU_VMOUNT_OP_BIND &&
        (!pc_ovl_bind_path_ok(req.src) || !pc_ovl_bind_path_ok(req.dst))) {
        fprintf(stderr, "pc_vmount: path rejected by whitelist\n");
        return 2;
    }
    if (req.op == PC_KSU_VMOUNT_OP_UNBIND && !pc_ovl_bind_path_ok(req.dst)) {
        fprintf(stderr, "pc_vmount: path rejected by whitelist\n");
        return 2;
    }

    int kfd = open_ksu_fd();
    if (kfd < 0) {
        fprintf(stderr, "pc_vmount: unauthorized (errno=%d)\n", errno);
        return 1;
    }
    int rc = ioctl(kfd, PC_KSU_IOCTL_VMOUNT, &req);
    int err = errno;
    close(kfd);
    if (rc != 0) {
        fprintf(stderr, "pc_vmount: failed (rc=%d errno=%d result=%d)\n", rc, err, req.result);
        return 1;
    }
    if (req.op == PC_KSU_VMOUNT_OP_LIST && req.src[0]) {
        printf("%s", req.src);
    }
    return 0;
}
