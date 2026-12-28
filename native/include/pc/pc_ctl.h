/* PhantomCore: 控制与诊断接口（架构 3.1 节原文） */
#ifndef PC_CTL_H
#define PC_CTL_H
#include <stdint.h>
#include "pc_poly.h"
/* 监督进程控制 socket: files/run/<PC_POLY_SOCK_CTL> (SOCK_SEQPACKET, 0600, 校验 SO_PEERCRED uid==自身) */
enum pc_ctl_cmd {
    PC_CTL_START = 1, PC_CTL_STOP, PC_CTL_STATUS,
    PC_CTL_GET_FB,          /* 应答附 SCM_RIGHTS(fb memfd) */
    PC_CTL_SH_STDIN, PC_CTL_SH_STDOUT,
    PC_CTL_VPID_DUMP,       /* 只读：live/zombie/total_alloc/total_release + 条目 JSON */
    PC_CTL_BINDERD_STATS,   /* 只读：procs/nodes/refs/fd_count/txn_total/txn_failed/fd_passed */
    PC_CTL_FDMAP_DUMP,      /* 只读：cloaked fd 区间与引擎 fd 清单 */
    PC_CTL_KSU_SYNC = 10,   /* M3-1b：校验并原子同步 KSU 策略与 overlay umount_uid */
    PC_CTL_KSU_STATUS = 11, /* M3-1b：只读查询 KSU 运行状态 JSON */
    PC_CTL_OVL_RELOAD = 12, /* M3-1b：触发 overlay.cfg 刷新以使运行中视图热重载 */
    PC_CTL_RESETPROP = 13,  /* M3-1c：虚拟 resetprop 读写共享属性区（支持 ro.* 原地更新） */
    PC_CTL_VMOUNT = 14,     /* M3-1c：虚拟 bind 绑定规则增删查（写入 overlay.cfg） */
    PC_CTL_APP_FREEZE = 15, /* M4-0b：校验 host_starttime 并执行 SIGSTOP/SIGCONT/SWEEP */
    PC_CTL_APP_LIFECYCLE = 16, /* M4-0b：前后台状态切换、空闲超时配置与生命周期快照 */
    PC_CTL_FUSION_SESSION = 17 /* M4-1a：融合会话注册表 CRUD 与单一前台 DISPLAY 租约 */
};
typedef struct pc_ctl_hdr { uint32_t magic; uint16_t version, cmd; uint32_t len; int32_t status; } pc_ctl_hdr_t;
#define PC_CTL_MAGIC PC_POLY_CTL_MAGIC /* 运行时多态控制通道魔数 */
#endif
