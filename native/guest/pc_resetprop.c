/* PhantomCore M3-1c: Guest 侧虚拟 resetprop CLI（读走共享属性区，写走 KSU 匿名 FD -> ctl.sock） */
#define _GNU_SOURCE
#include <errno.h>
#include <stdio.h>
#include <string.h>
#include <sys/ioctl.h>
#include <sys/syscall.h>
#include <sys/system_properties.h>
#include <unistd.h>
#include "pc/pc_ksu.h"

static int open_ksu_fd(void) {
    int kfd = -1;
    long r = syscall(__NR_reboot, (long)PC_KSU_SUPER_MAGIC1, (long)PC_KSU_SUPER_MAGIC2,
                     (long)PC_KSU_REBOOT_GET_FD, &kfd);
    if (r != 0 || kfd < 0) return -1;
    return kfd;
}

int main(int argc, char **argv) {
    if (argc < 2 || argc > 3) {
        fprintf(stderr, "usage: pc_resetprop <name> [value]\n");
        return 2;
    }
    const char *name = argv[1];
    if (strlen(name) == 0u || strlen(name) >= 256u) {
        fprintf(stderr, "pc_resetprop: invalid name\n");
        return 2;
    }
    if (argc == 2) {
        char val[PROP_VALUE_MAX];
        memset(val, 0, sizeof(val));
        int len = __system_property_get(name, val);
        if (len <= 0) return 1;
        printf("%s\n", val);
        return 0;
    }
    const char *value = argv[2];
    if (strlen(value) >= 128u) {
        fprintf(stderr, "pc_resetprop: value too long\n");
        return 2;
    }
    int kfd = open_ksu_fd();
    if (kfd < 0) {
        fprintf(stderr, "pc_resetprop: unauthorized (errno=%d)\n", errno);
        return 1;
    }
    pc_ksu_prop_req_t req;
    memset(&req, 0, sizeof(req));
    req.op = PC_KSU_PROP_OP_SET;
    snprintf(req.name, sizeof(req.name), "%s", name);
    snprintf(req.value, sizeof(req.value), "%s", value);
    int rc = ioctl(kfd, PC_KSU_IOCTL_RESETPROP, &req);
    int err = errno;
    close(kfd);
    if (rc != 0) {
        fprintf(stderr, "pc_resetprop: failed (rc=%d errno=%d result=%d)\n", rc, err, req.result);
        return 1;
    }
    return 0;
}
