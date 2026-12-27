/* PhantomCore: 运行时页大小。进程启动时写一次，绝不硬编码页大小。 */
#include <unistd.h>
#include "pc/pc_base.h"

size_t g_pc_host_page_size;

/* 供各 bionic 进程入口调用 */
void pc_common_page_init(void) {
    long ps = sysconf(_SC_PAGESIZE);
    g_pc_host_page_size = ps > 0 ? (size_t)ps : 1; /* 查询失败时退化为 1，避免除零；正常不会发生 */
}
