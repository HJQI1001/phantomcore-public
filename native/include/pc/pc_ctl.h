/* PhantomCore: 控制与诊断接口（架构 3.1 节原文） */
#ifndef PC_CTL_H
#define PC_CTL_H
#include <stdint.h>
/* 监督进程控制 socket: files/run/ctl.sock (SOCK_SEQPACKET, 0600, 校验 SO_PEERCRED uid==自身) */
enum pc_ctl_cmd {
    PC_CTL_START = 1, PC_CTL_STOP, PC_CTL_STATUS,
    PC_CTL_GET_FB,          /* 应答附 SCM_RIGHTS(fb memfd) */
    PC_CTL_SH_STDIN, PC_CTL_SH_STDOUT,
    PC_CTL_VPID_DUMP,       /* 只读：live/zombie/total_alloc/total_release + 条目 JSON */
    PC_CTL_BINDERD_STATS,   /* 只读：procs/nodes/refs/fd_count/txn_total/txn_failed/fd_passed */
    PC_CTL_FDMAP_DUMP       /* 只读：cloaked fd 区间与引擎 fd 清单 */
};
typedef struct pc_ctl_hdr { uint32_t magic; uint16_t version, cmd; uint32_t len; int32_t status; } pc_ctl_hdr_t;
#define PC_CTL_MAGIC 0x4C544350u /* "PCTL" */
#endif
