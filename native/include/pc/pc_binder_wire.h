/* PhantomCore: binderd 线上帧与内部结构（架构 3.1 节原文） */
#ifndef PC_BINDER_WIRE_H
#define PC_BINDER_WIRE_H
#include <stdint.h>
#include <linux/android/binder.h>   /* BC_* / BR_* / flat_binder_object 一律用 UAPI，不自定义 */
#include "pc_base.h"
#include "pc_poly.h"

/* 传输：AF_UNIX SOCK_SEQPACKET，一帧一个 sendmsg；大载荷放 per-thread arena memfd。 */
#define PC_BW_MAGIC       PC_POLY_BW_MAGIC /* 运行时多态 Binder 帧魔数 */
#define PC_BW_ARENA_SIZE  (2u << 20)
#define PC_BW_MAP_SIZE    (1u << 20)   /* 每进程事务区 memfd；/dev/binder 返回的 fd 是进程控制 socket(可 epoll) */
_Static_assert((PC_BW_MAP_SIZE % 65536u) == 0, "map size 64k aligned");
_Static_assert((PC_BW_ARENA_SIZE % 65536u) == 0, "arena size 64k aligned");
#define PC_BW_MAX_FDS     64u

enum pc_bw_type {
    PC_BW_OPEN = 1,      /* c->s 进程首次打开 binder；s->c OPEN_OK + SCM_RIGHTS(map memfd) */
    PC_BW_OPEN_OK,
    PC_BW_WORK,          /* s->c 进程 socket 上的就绪通知(servicemanager 走 epoll 轮询) */
    PC_BW_ATTACH,        /* c->s 线程连接：proc_id + SCM_RIGHTS(arena memfd) */
    PC_BW_MMAP,          /* c->s Guest 映射基址 guest_base/len */
    PC_BW_SET_CTX_MGR,   /* BINDER_SET_CONTEXT_MGR[_EXT] */
    PC_BW_SET_MAX_THREADS,
    PC_BW_WRITE_READ,    /* c->s BC 流在 arena[0..write_len)；事务数据紧随其后 */
    PC_BW_READ_DONE,     /* s->c BR 流在 arena[read_off..]；SCM_RIGHTS = 本次投递的 fd */
    PC_BW_FREEZE,        /* BINDER_FREEZE */
    PC_BW_FROZEN_INFO,   /* BINDER_GET_FROZEN_INFO */
    PC_BW_THREAD_EXIT,
    PC_BW_STATS,         /* 只读诊断 */
    PC_BW_ERROR
};

typedef struct pc_bw_hdr {
    uint32_t magic;
    uint16_t version;    /* PC_PROTO_VERSION */
    uint16_t type;       /* enum pc_bw_type */
    uint32_t seq;
    int32_t  status;     /* 应答：0 或 -errno */
    uint32_t proc_id;
    uint32_t tid;        /* Guest 线程 tid */
    uint32_t n_fds;      /* 必须等于 SCM_RIGHTS 实收数，否则整帧丢弃并全部 close */
    uint32_t write_len;
    uint32_t read_off;
    uint32_t read_cap;
    uint32_t read_len;
    uint32_t flags;      /* bit0: O_NONBLOCK */
    uint64_t arg0, arg1; /* MMAP: guest_base,len */
} pc_bw_hdr_t;
_Static_assert(sizeof(pc_bw_hdr_t) == 64, "wire header is 64 bytes");

/* binderd 内部 */
struct bd_buf;     /* 定义在 binderd/binderd_priv.h */
struct bd_thread;  /* 定义在 binderd/binderd_priv.h */
typedef struct pc_binder_proc pc_binder_proc_t;
typedef struct pc_binder_death {
    uint64_t cookie; pc_binder_proc_t *watcher; struct pc_binder_death *next; uint8_t sent;
} pc_binder_death_t;
typedef struct pc_binder_txn pc_binder_txn_t;
typedef struct pc_binder_node {
    pc_binder_proc_t *owner;          /* NULL = owner 已死 */
    uint64_t ptr, cookie;
    uint32_t flags;                   /* FLAT_BINDER_FLAG_*，含 TXN_SECURITY_CTX */
    uint32_t strong, weak;
    uint8_t  has_async_in_flight;     /* oneway 串行：BC_FREE_BUFFER 后放下一条 */
    pc_binder_txn_t *async_head, *async_tail;
    pc_binder_death_t *deaths;
    struct pc_binder_node *next;      /* 属主链表，Phase 1 节点量级仅数千 */
    uint32_t nrefs;                   /* 指向本节点的引用槽数；属主已死且归零时释放 */
} pc_binder_node_t;
typedef struct pc_binder_ref { uint32_t desc, strong, weak; pc_binder_node_t *node; } pc_binder_ref_t;
struct pc_binder_txn {
    pc_binder_node_t *target;
    pc_binder_proc_t *from_proc, *to_proc;
    int32_t from_tid, to_tid;
    pc_binder_txn_t *from_parent, *to_parent; /* 事务栈：嵌套回调投递回等待线程 */
    uint32_t code, flags, sender_vpid, sender_vuid;
    uint32_t buf_off, data_size, offs_size;   /* 在接收方 map memfd 内 */
    pc_binder_txn_t *qnext;
    /* ---- 运行期追加：没有空闲 looper 时，已翻译好的 BR 暂存在进程待办队列 ---- */
    uint8_t  br[96];                          /* BR 命令 + transaction_data + secctx 指针 */
    uint32_t br_len, br_nfds;
    int      br_fds[PC_BW_MAX_FDS];
};
#define PC_BINDER_REFS_MAX 4096u /* PC_ALLOW: Binder 引用表最大槽位数，与页大小无关 */
struct pc_binder_proc {
    uint32_t id; int32_t host_pid, vpid; uint32_t vuid;
    uint64_t guest_map_base; uint32_t map_len; int map_fd; void *srv_map;
    uint32_t max_threads; uint8_t frozen;
    pc_binder_ref_t refs[PC_BINDER_REFS_MAX];  /* 下标即 handle；0 = context manager */
    pc_binder_node_t *nodes;
    pc_binder_txn_t *todo_head, *todo_tail;
    /* ---- 以下为实现追加的运行期字段（仅追加，不改动上面架构定义的字段） ---- */
    int used;                              /* 槽位是否占用 */
    int ctl_fd;                            /* 进程控制连接 */
    struct bd_buf *bufs;                   /* 已分配的接收缓冲链表 */
    uint32_t async_space;                  /* oneway 已占用字节 */
    struct bd_thread *threads[16];         /* 线程连接 */
    int nthreads;
};
#endif
