/* PhantomCore ULX 内部接口（freestanding） */
#ifndef PC_ULX_PRIV_H
#define PC_ULX_PRIV_H
#include "pc/pc_ulx.h"
#include "../engine/raw.h"

/* 启动描述：来自首次启动参数或 execve 参数文件 */
typedef struct ulx_boot {
    const char *root, *run, *ulx;
    int vpid_fd;
    int cloak_base;
    int inherited;     /* 过滤器已继承 */
    int nofilter;
    int debuggable;    /* 仅 debuggable 包允许读取测试开关 */
    int from_exec;     /* 由引擎 execve 再入 */
    const char *target;   /* Guest 目标路径 */
    const char *execfn;   /* AT_EXECFN */
    const char **argv;
    int argc;
    const char **envp;
    int envc;
    uint32_t shebang_depth;
} ulx_boot_t;

pc_err_t pc_ulx_map_host(int fd, pc_ulx_image_t *out);
long ulx_open_guest(const ulx_boot_t *b, const char *guest);
int ulx_shebang(const ulx_boot_t *b, ulx_boot_t *out, char *store, size_t store_cap);
long ulx_load_interp(const ulx_boot_t *b, const pc_ulx_image_t *exe, pc_ulx_image_t *interp, int *has);

extern unsigned long g_ulx_hwcap, g_ulx_hwcap2, g_ulx_minsigstksz;
extern size_t g_ulx_pagesz;
#endif
