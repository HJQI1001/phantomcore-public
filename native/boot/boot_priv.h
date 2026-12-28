/* PhantomCore M1 监督进程内部接口 */
#ifndef PC_BOOT_PRIV_H
#define PC_BOOT_PRIV_H
#include <stdint.h>
#include <stddef.h>
#include "pc/pc_vpid_ops.h"

typedef struct boot_cfg {
    char files[400];     /* App files 目录 */
    char nlib[400];      /* nativeLibraryDir */
    char root[420];      /* files/guest/rootfs */
    char run[420];       /* files/run */
    char diag[420];      /* files/diag */
    char logs[420];      /* files/logs */
    int autostart;
    int debuggable;      /* 仅 debuggable 包允许测试开关与 App 域负对照 */
    char backend_req[32]; /* 请求的后端名称：ulx（默认）或 gvisor */
} boot_cfg_t;

extern boot_cfg_t g_boot;
extern pc_vpid_table_t *g_vtab;
extern int g_vtab_fd;
extern int g_fb_fd;
extern int g_binderd_pid, g_guest_pid;
extern int g_cloak_base;             /* Guest 引擎 fd 区间起点 */
extern int g_sh_in, g_sh_out;       /* 监督进程侧：写 stdin / 读 stdout */
extern char g_nonce[20];
extern int g_guest_ready;
extern char g_gate_error[256]; /* rootfs 门禁拦截原因（为空表示通过） */

void boot_probe(void);
void boot_neg_app_execv(void); /* P1a：App 域 fork()+execv 负对照，写入真实 errno */
int boot_rootfs_gate(void);    /* P1b：启动前 rootfs ELF 与页大小门禁（§4.4） */
void boot_rlimit(void);
int boot_props_init(void);
int boot_prop_set(const char *name, const char *value); /* 返回 property_service 结果码 */
int boot_prop_reset(const char *name, const char *value); /* M3-1c：支持 ro.* 原地原子更新 */
int boot_prop_get(const char *name, char *out, size_t cap); /* M3-1c：读取共享属性区当前值 */
int boot_propsvc_init(void);
int boot_propsvc_fd(void);
void boot_propsvc_read(void);
int boot_logsink_init(void);
int boot_logsink_fd(void);
void boot_logsink_read(void);
int boot_ctl_init(void);
int boot_ctl_fd(void);
void boot_ctl_accept(void);
void boot_ctl_client_read(int fd);
void boot_ctl_guest_output(const char *buf, size_t n);
void boot_diag_dump(void);
size_t boot_fdmap_json(char *out, size_t cap); /* cloaked fd 区间与各 Guest 进程的引擎 fd 清单 */
int boot_start_ulx_impl(void);
void boot_stop_ulx_impl(uint32_t timeout_ms);
int boot_backend_init(void);
void boot_backend_destroy(void);
int boot_start_guest(void);
void boot_stop_guest(void);
void boot_write_pids(void);
uint64_t boot_now_ms(void);
/* M4-0b：按应用隐身真后台与空闲 SIGSTOP/SIGCONT 控制 */
void boot_lifecycle_init(void);
void boot_lifecycle_tick(void);
uint32_t boot_lifecycle_sweep_resume(void);
int boot_lifecycle_cmd_freeze(const char *buf, uint32_t n, char *resp, size_t cap, size_t *out_len);
int boot_lifecycle_cmd_lifecycle(const char *buf, uint32_t n, char *resp, size_t cap, size_t *out_len);
/* M4-1a：融合模式会话注册表与虚拟 displayId=0 契约 */
void boot_fusion_init(void);
void boot_fusion_sync_props(void);
int boot_fusion_cmd(const char *buf, uint32_t n, char *resp, size_t cap, size_t *out_len);
#endif
