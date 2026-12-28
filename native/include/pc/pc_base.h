/* PhantomCore: 页对齐宏与统一错误码（架构 3.1 节原文） */
#ifndef PC_BASE_H
#define PC_BASE_H
#include <stddef.h>
#include <stdint.h>
#if defined(__linux__) || defined(__ANDROID__)
#include <linux/limits.h>
#else
#include <limits.h>
#endif

/* 页大小：进程启动时写一次。bionic 进程: (size_t)sysconf(_SC_PAGESIZE)；
 * freestanding 的 ulx stub: 读自身 auxv AT_PAGESZ（与 bionic sysconf 同源）。 */
extern size_t g_pc_host_page_size;

#define PC_PAGE_ALIGN_DOWN(v) ((uintptr_t)(v) & ~((uintptr_t)g_pc_host_page_size - 1u))
#define PC_PAGE_ALIGN_UP(v)   PC_PAGE_ALIGN_DOWN((uintptr_t)(v) + g_pc_host_page_size - 1u)
#define PC_PATH_MAX PATH_MAX
#define PC_PROTO_VERSION 1u
#define PC_CLOAK_RESERVE 256 /* 高槽位隐藏 FD 保留区大小，覆盖 PC_CLOAK_DYNAMIC 最大偏移 128 与动态槽位 */

typedef enum pc_err {
    PC_OK = 0,
    PC_E_SYS = -1,        /* 系统调用失败，附带 -errno */
    PC_E_NOMEM = -2,
    PC_E_ELF = -3,        /* 非法/不支持的 ELF */
    PC_E_INTERP = -4,     /* linker64 缺失 */
    PC_E_PROTO = -5,      /* IPC 帧版本/长度错误 */
    PC_E_NOSLOT = -6,     /* 定长表已满 */
    PC_E_NOENT = -7,
    PC_E_PERM = -8,
    PC_E_DEAD = -9,       /* 对端进程已退出 */
    PC_E_TIMEOUT = -10,
    PC_E_ALIGN = -11      /* 16KB 段对齐或同页 W+X 权限冲突 */
} pc_err_t;

#if !__STDC_HOSTED__
#else
#include <unistd.h>
static inline void pc_page_init(void) { g_pc_host_page_size = (size_t)sysconf(_SC_PAGESIZE); }
#endif
#endif
