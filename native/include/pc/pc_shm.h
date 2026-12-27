/* PhantomCore: 共享内存三级回落接口（bionic 进程共用，F-5 / §4.5） */
#ifndef PC_SHM_H
#define PC_SHM_H
#include <stddef.h>

/* 仅 debuggable 包允许读取 files/run/test.force_no_memfd 强制回落开关 */
void pc_shm_set_debuggable(int on);

/* 创建共享内存文件描述符：
 *   1) memfd_create -> *how = "ok"
 *   2) open(<run_dir>/tmp, O_TMPFILE) -> *how = "fallback_tmpfile"
 *   3) open(<run_dir>/tmp/.shm-<pid>-<seq>, O_CREAT|O_EXCL) 后立即 unlink -> *how = "fallback_unlinked"
 * size > 0 时自动 ftruncate；失败返回 -1。 */
int pc_shm_create(const char *name, const char *run_dir, size_t size, int cloexec, const char **how);

/* 兼容旧接口：等价于 pc_shm_create(name, tmpdir, 0, 1, how) */
int pc_memfd_create_fallback(const char *name, const char *tmpdir, const char **how);

#endif
