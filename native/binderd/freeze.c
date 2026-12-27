/* PhantomCore M4: BINDER_FREEZE / BINDER_GET_FROZEN_INFO。
 * BC_REQUEST_FREEZE_NOTIFICATION 在 android14-release libbinder 中不存在，按架构备注不实现。 */
#include <string.h>
#include <errno.h>
#include <linux/android/binder.h>
#include "binderd_priv.h"

pc_binder_proc_t *bd_proc_iter(int i);

/* binder_freeze_info: pid, enable, timeout_ms */
int bd_freeze(pc_binder_proc_t *caller, const void *arg, size_t len) {
    (void)caller;
    if (!arg || len < 12) return -EINVAL;
    uint32_t pid, enable;
    memcpy(&pid, arg, 4);
    memcpy(&enable, (const char *)arg + 4, 4);
    for (int i = 0; i < 256; i++) {
        pc_binder_proc_t *p = bd_proc_iter(i);
        if (p && p->used && (uint32_t)p->vpid == pid) {
            p->frozen = enable ? 1 : 0;
            return 0;
        }
    }
    return -EINVAL; /* 找不到目标进程 */
}

/* binder_frozen_status_info: pid, sync_recv, async_recv */
int bd_frozen_info(pc_binder_proc_t *caller, void *arg) {
    (void)caller;
    if (!arg) return -EINVAL;
    uint32_t pid;
    memcpy(&pid, arg, 4);
    uint32_t zero = 0;
    memcpy((char *)arg + 4, &zero, 4);
    memcpy((char *)arg + 8, &zero, 4);
    (void)pid;
    return 0;
}
