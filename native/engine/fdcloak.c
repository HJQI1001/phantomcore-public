/* PhantomCore: 引擎 fd 的高槽位管理。
 * [cloak_base, nofile) 归引擎所有：过滤器让 Guest 对该区间的 close/dup/dup3/fcntl 陷入，这里拒绝。 */
#include <linux/fcntl.h>
#include "pc/pc_poly.h"
#include "raw.h"

/* cloak_base 起前 8 个槽留给固定用途（+0 = vpid 表），动态槽位起始偏移支持编译期多态 */
#define PC_CLOAK_DYNAMIC PC_POLY_CLOAK_DYNAMIC

long pc_cloak_fd(long fd) {
    if (fd < 0) return fd;
    /* 不用 CLOEXEC：AC-02 要求 cloaked fd 在 execve 之后的新镜像里仍然有效 */
    long n = pc_sys3(__NR_fcntl, fd, F_DUPFD, g_pc.cloak_base + PC_CLOAK_DYNAMIC);
    pc_sys1(__NR_close, fd);
    return n;
}

void pc_uncloak_close(long fd) {
    if (fd >= 0) pc_sys1(__NR_close, fd);
}

/* 过滤器陷入的 close/dup/fcntl(fd>=base) 与 dup3(任一端>=base)：对 Guest 表现为无效 fd */
long pc_cloak_guard(long nr, const uint64_t a[6]) {
    if ((int)a[0] >= g_pc.cloak_base) return -EBADF;
    if (nr == PC_NR_dup3 && (int)a[1] >= g_pc.cloak_base) return -EBADF;
    /* 低 fd 经 F_DUPFD/F_DUPFD_CLOEXEC 复制到 cloaked 区间：拒绝，Guest 不得占用引擎槽位 */
    if (nr == PC_NR_fcntl && ((int)a[1] == F_DUPFD || (int)a[1] == F_DUPFD_CLOEXEC) &&
        (int)a[2] >= g_pc.cloak_base)
        return -EBADF;
    return pc_sys3(nr, a[0], a[1], a[2]);
}
