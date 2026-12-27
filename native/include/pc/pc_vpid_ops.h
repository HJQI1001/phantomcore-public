/* PhantomCore: 虚拟 PID 表的纯原子操作。
 * 引擎(freestanding)、监督进程、binderd、宿主单测共用 engine/vpid.c，
 * 因此这里不依赖任何系统调用，starttime 由调用方读取后传入。 */
#ifndef PC_VPID_OPS_H
#define PC_VPID_OPS_H
#include "pc_vpid.h"

/* guest_exe 字段布局："exe路径\0argv0\0argv1\0...\0\0"，超长截断 */
void pc_vpid_table_init(pc_vpid_table_t *t);
/* 预留一个槽位并分配新 vpid；返回槽下标，表满返回 -1 */
int pc_vpid_reserve(pc_vpid_table_t *t, int32_t vppid, uint32_t vuid, uint32_t vgid,
                    int32_t vpgid, int32_t vsid);
/* 填写宿主 pid 与启动时刻并置 LIVE；槽位已被他人复用时不做任何事 */
void pc_vpid_publish(pc_vpid_table_t *t, int slot, int32_t vpid, int32_t host_pid,
                     uint64_t starttime);
int pc_vpid_find_vpid(pc_vpid_table_t *t, int32_t vpid);     /* 找不到返回 -1 */
int pc_vpid_find_host(pc_vpid_table_t *t, int32_t host_pid); /* 找不到返回 -1 */
/* 仅当槽位仍属于该 vpid 时释放；返回 1 表示本次完成释放 */
int pc_vpid_release(pc_vpid_table_t *t, int slot, int32_t vpid);
#endif
