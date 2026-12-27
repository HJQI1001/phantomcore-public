/* PhantomCore: 用户态 ELF 加载器接口（架构 3.1 节原文） */
#ifndef PC_ULX_H
#define PC_ULX_H
#include <elf.h>
#include <stdint.h>
#include "pc_base.h"

typedef struct pc_ulx_image {
    uintptr_t load_bias, map_lo, map_hi;
    uintptr_t entry, phdr;
    uint16_t  phnum, phent, e_type;
    uint64_t  max_align;            /* max(p_align, 页)；GSI Android 14 实测 0x10000 */
    uint32_t  gnu_features;         /* PT_GNU_PROPERTY 解析出的 AArch64 特性位：BTI=1, PAC=2 */
    char      interp[256];          /* PT_INTERP，空串 = 静态 */
} pc_ulx_image_t;

typedef struct pc_ulx_req {
    const char *guest_root, *guest_path;
    const char *const *argv, *const *envp;
    uint32_t shebang_depth;         /* 上限 4，超出 -ELOOP */
    int vpid_fd, cloak_base;
    uint32_t flags;                 /* bit0: seccomp 过滤器已继承，禁止重复安装 */
} pc_ulx_req_t;

pc_err_t pc_ulx_map(int fd, pc_ulx_image_t *out);          /* 匿名映射 + 拷贝 + mprotect */
void *pc_ulx_build_stack(const pc_ulx_req_t *, const pc_ulx_image_t *exe,
                         const pc_ulx_image_t *interp);    /* 返回 16B 对齐 sp */
_Noreturn void pc_ulx_enter(void *sp, uintptr_t entry);    /* asm: mov sp; 清 x0..x7; br */
#endif
