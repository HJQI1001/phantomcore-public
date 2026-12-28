/* PhantomCore M3-1c: 无调试注入的标准 Zygisk API v4 ABI 与夹具跟踪结构 */
#ifndef PC_ZYGISK_H
#define PC_ZYGISK_H

#include <stddef.h>
#include <stdint.h>

#define PC_ZYGISK_API_VERSION                4L

/* Zygisk API v4 选项标志 */
#define PC_ZYGISK_OPTION_FORCE_DENYLIST_UNMOUNT 0u
#define PC_ZYGISK_OPTION_DLCLOSE_MODULE_LIBRARY 1u

/* 进程状态标志 */
#define PC_ZYGISK_PROCESS_GRANTED_ROOT       1u
#define PC_ZYGISK_PROCESS_ON_DENYLIST        2u

/* 回调轨迹位掩码（供示例模块与原生夹具校验顺序） */
#define PC_ZYGISK_TRACE_PRE_APP              (1u << 0)
#define PC_ZYGISK_TRACE_POST_APP             (1u << 1)
#define PC_ZYGISK_TRACE_PRE_SERVER           (1u << 2)
#define PC_ZYGISK_TRACE_POST_SERVER          (1u << 3)

/* 宿主应用特化参数（自然对齐） */
typedef struct pc_zygisk_app_args {
    int32_t     uid;
    int32_t     gid;
    const char *process_name;
    const char *app_data_dir;
    uint32_t    runtime_flags;
    uint32_t    reserved;
} pc_zygisk_app_args_t;

/* 宿主服务特化参数（自然对齐） */
typedef struct pc_zygisk_server_args {
    int32_t     uid;
    int32_t     gid;
    uint64_t    permitted_capabilities;
    uint64_t    effective_capabilities;
} pc_zygisk_server_args_t;

/* 模块向框架注册的 API v4 回调表（64 位下严格 48 字节） */
typedef struct pc_zygisk_module_abi {
    long api_version;
    void *impl;
    void (*preAppSpecialize)(void *impl, pc_zygisk_app_args_t *args);
    void (*postAppSpecialize)(void *impl, const pc_zygisk_app_args_t *args);
    void (*preServerSpecialize)(void *impl, pc_zygisk_server_args_t *args);
    void (*postServerSpecialize)(void *impl, const pc_zygisk_server_args_t *args);
} pc_zygisk_module_abi_t;

/* 框架向模块暴露的 API v4 函数指针表（64 位下严格 80 字节） */
typedef struct pc_zygisk_api_table {
    void *impl;
    int  (*registerModule)(struct pc_zygisk_api_table *table, const pc_zygisk_module_abi_t *module);
    void (*hookJniNativeMethods)(void *env, const char *class_name, void *methods, int num_methods);
    void (*pltHookRegister)(uint64_t dev, uint64_t ino, const char *symbol, void *new_func, void **old_func);
    int  (*exemptFd)(int fd);
    int  (*pltHookCommit)(void);
    int  (*connectCompanion)(void *impl);
    void (*setOption)(void *impl, uint32_t opt);
    int  (*getModuleDir)(void *impl);
    uint32_t (*getFlags)(void *impl);
} pc_zygisk_api_table_t;

#if UINTPTR_MAX == 0xFFFFFFFFFFFFFFFFULL
_Static_assert(sizeof(pc_zygisk_module_abi_t) == 48u, "pc_zygisk_module_abi_t abi");
_Static_assert(sizeof(pc_zygisk_api_table_t) == 80u, "pc_zygisk_api_table_t abi");
#endif

typedef void (*pc_zygisk_entry_fn)(pc_zygisk_api_table_t *api, void *env);

/* 夹具共享回调记录（供单测与真机验证夹具检查顺序与选项） */
typedef struct pc_zygisk_trace {
    uint32_t flags;
    uint32_t registered_api;
    uint32_t callback_mask;
    uint32_t call_count;
    uint32_t order[8];
    uint32_t force_denylist_unmount;
    uint32_t dlclose_requested;
} pc_zygisk_trace_t;

#endif
