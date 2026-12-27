/* PhantomCore M4 binderd 内部接口。
 * 设计：单线程 epoll。每个 Guest 进程一条控制连接（open /dev/binder 得到的 fd），
 * 每个 Guest 线程一条线程连接（ATTACH）。事务数据经 arena memfd 传递，
 * 投递给接收方时复制进接收方的 map memfd，并把 Guest 侧地址写回 BR 结构。 */
#ifndef PC_BINDERD_PRIV_H
#define PC_BINDERD_PRIV_H
#include <stdint.h>
#include <stddef.h>
#include "pc/pc_binder_wire.h"

#define BD_MAX_THREADS 16
#define BD_MAX_FDS PC_BW_MAX_FDS

typedef struct bd_conn bd_conn_t;
typedef struct bd_thread bd_thread_t;

/* 接收缓冲持有的引用：BC_FREE_BUFFER 时归还（与内核语义一致） */
typedef struct bd_held {
    pc_binder_node_t *node;
    uint32_t desc;
    uint8_t strong;
} bd_held_t;

/* 接收缓冲：map memfd 内的一段 */
typedef struct bd_buf {
    uint32_t off, size;       /* size 含对齐 */
    uint32_t data_size, offs_size;
    uint8_t free, async;
    pc_binder_node_t *async_node; /* oneway 缓冲所属目标节点：释放后派发它的下一条 */
    bd_held_t *held;
    uint32_t nheld, held_cap;
    struct bd_buf *next;
} bd_buf_t;

struct bd_thread {
    int used;
    int fd;                   /* 线程连接 */
    int32_t tid;
    int arena_fd;
    uint8_t *arena;
    pc_binder_proc_t *proc;
    /* 待返回给该线程的 BR 流 */
    uint8_t out[16384];
    uint32_t out_len;
    int out_fds[BD_MAX_FDS];
    uint32_t out_nfds;
    int waiting;              /* 已收到 WRITE_READ 请求，等待可回复 */
    pc_bw_hdr_t req;          /* 等待中的请求头 */
    pc_binder_txn_t *txn_stack; /* 该线程正在处理的事务（栈顶） */
    int looper;
    uint32_t spawn_sent;
};

typedef struct bd_stats {
    uint64_t procs, nodes, refs, open_fds, txn_total, txn_failed, oneway_total, fd_passed, death_sent;
} bd_stats_t;
extern bd_stats_t g_bd_stats;

/* 输出 BR */
int bd_out_u32(bd_thread_t *t, uint32_t v);
int bd_out_mem(bd_thread_t *t, const void *p, size_t n);
void bd_reply_thread(bd_thread_t *t);

/* proc.c */
pc_binder_proc_t *bd_proc_by_id(uint32_t id);
pc_binder_proc_t *bd_proc_create(int ctl_fd, int32_t host_pid, uint32_t vuid, int32_t vpid);
void bd_proc_destroy(pc_binder_proc_t *p);
void bd_proc_foreach_cleanup(void);
pc_binder_node_t *bd_node_get(pc_binder_proc_t *p, uint64_t ptr, uint64_t cookie, uint32_t flags, int create);
pc_binder_ref_t *bd_ref_get(pc_binder_proc_t *p, pc_binder_node_t *n, int create);
pc_binder_node_t *bd_node_by_ref(pc_binder_proc_t *p, uint32_t desc);
void bd_ref_inc(pc_binder_proc_t *p, uint32_t desc, int strong);
void bd_ref_dec(pc_binder_proc_t *p, uint32_t desc, int strong); /* 强弱计数都归零时释放槽位 */
void bd_ref_drop(pc_binder_proc_t *p, uint32_t desc);            /* 无条件释放槽位 */
void bd_node_release(pc_binder_node_t *n);                       /* 属主销毁时调用；仍被引用则保留 */
extern pc_binder_proc_t *bd_ctxmgr;
extern pc_binder_node_t *bd_ctxmgr_node;

/* txn.c */
/* fds 中被事务接管的项置为 -1，其余仍归调用方关闭。data_cap 为事务数据区可用字节数。 */
int bd_handle_write(bd_thread_t *t, const uint8_t *bc, uint32_t bc_len, const uint8_t *arena_data,
                    uint64_t data_cap, int *fds, uint32_t nfds);
void bd_deliver_pending(pc_binder_proc_t *p);
void bd_txn_proc_died(pc_binder_proc_t *p);
int bd_buf_alloc(pc_binder_proc_t *p, uint32_t data_size, uint32_t offs_size, int async, bd_buf_t **out);
void bd_buf_free(pc_binder_proc_t *p, uint32_t off); /* 归还缓冲持有的引用并释放 */
void bd_buf_destroy(bd_buf_t *b);                    /* 只释放内存（进程销毁路径） */
void bd_txn_free(pc_binder_txn_t *x);

/* death.c */
void bd_death_request(bd_thread_t *t, uint32_t handle, uint64_t cookie);
void bd_death_clear(bd_thread_t *t, uint32_t handle, uint64_t cookie);
void bd_death_done(bd_thread_t *t, uint64_t cookie);
void bd_death_proc_died(pc_binder_proc_t *p);
void bd_death_cleanup_proc(pc_binder_proc_t *p);

/* freeze.c */
int bd_freeze(pc_binder_proc_t *caller, const void *arg, size_t len);
int bd_frozen_info(pc_binder_proc_t *caller, void *arg);

/* stats.c */
void bd_stats_json(char *out, size_t cap);
#endif
