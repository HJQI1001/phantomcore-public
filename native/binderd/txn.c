/* PhantomCore M4: 事务处理、缓冲分配、事务栈、oneway 串行队列。 */
#include <stdlib.h>
#include <string.h>
#include <errno.h>
#include <unistd.h>
#include <linux/android/binder.h>
#include "binderd_priv.h"

pc_binder_proc_t *bd_proc_iter(int i);

static uint32_t align8(uint32_t v) { return (v + 7u) & ~7u; }

/* ---------------- 输出 ---------------- */
int bd_out_u32(bd_thread_t *t, uint32_t v) { return bd_out_mem(t, &v, 4); }
int bd_out_mem(bd_thread_t *t, const void *p, size_t n) {
    if (t->out_len + n > sizeof t->out) return -1;
    memcpy(t->out + t->out_len, p, n);
    t->out_len += (uint32_t)n;
    return 0;
}

/* ---------------- 缓冲分配：首适配空闲链表，16B 对齐 ---------------- */
int bd_buf_alloc(pc_binder_proc_t *p, uint32_t data_size, uint32_t offs_size, int async, bd_buf_t **out) {
    uint64_t need64 = (((uint64_t)data_size + 7u) & ~7ull) + offs_size;
    need64 = (need64 + 15u) & ~15ull;
    if (need64 == 0) need64 = 16;
    if (need64 > p->map_len) return -ENOSPC;
    uint32_t need = (uint32_t)need64;
    if (async && (uint64_t)p->async_space + need > p->map_len / 2) return -ENOSPC;
    /* 收集已用区间并排序，找空隙 */
    uint32_t best = UINT32_MAX;
    /* 简单：按偏移排序的链表 */
    uint32_t cand = 0;
    for (;;) {
        int overlap = 0;
        uint32_t next_end = 0;
        for (bd_buf_t *b = p->bufs; b; b = b->next) {
            if (cand < b->off + b->size && b->off < cand + need) {
                overlap = 1;
                next_end = b->off + b->size;
                break;
            }
        }
        if (!overlap) { best = cand; break; }
        cand = (next_end + 15u) & ~15u;
        if (cand > p->map_len - need) break;
    }
    if (best == UINT32_MAX) return -ENOSPC;
    bd_buf_t *b = calloc(1, sizeof *b);
    if (!b) return -ENOMEM;
    /* 每个对象占 offsets 数组一项，最多持有这么多引用 */
    b->held_cap = offs_size / 8u;
    if (b->held_cap) {
        b->held = calloc(b->held_cap, sizeof *b->held);
        if (!b->held) { free(b); return -ENOMEM; }
    }
    b->off = best;
    b->size = need;
    b->data_size = data_size;
    b->offs_size = offs_size;
    b->async = (uint8_t)async;
    b->next = p->bufs;
    p->bufs = b;
    if (async) p->async_space += need;
    *out = b;
    return 0;
}

void bd_buf_destroy(bd_buf_t *b) {
    free(b->held);
    free(b);
}

void bd_buf_free(pc_binder_proc_t *p, uint32_t off) {
    bd_buf_t **pp = &p->bufs;
    while (*pp) {
        if ((*pp)->off == off) {
            bd_buf_t *b = *pp;
            *pp = b->next;
            if (b->async && p->async_space >= b->size) p->async_space -= b->size;
            for (uint32_t i = 0; i < b->nheld; i++) {
                const bd_held_t *h = &b->held[i];
                if (p->refs[h->desc].node == h->node) bd_ref_dec(p, h->desc, h->strong);
            }
            bd_buf_destroy(b);
            return;
        }
        pp = &(*pp)->next;
    }
}

void bd_txn_free(pc_binder_txn_t *x) { free(x); }

/* ---------------- 对象翻译 ---------------- */
/* 投递引用：计数 +1，并记到接收缓冲上 */
static void hold_ref(pc_binder_proc_t *to, bd_buf_t *b, const pc_binder_ref_t *r, int strong) {
    uint32_t desc = (uint32_t)(r - to->refs);
    bd_ref_inc(to, desc, strong);
    if (desc && b->nheld < b->held_cap) {
        bd_held_t *h = &b->held[b->nheld++];
        h->node = to->refs[desc].node;
        h->desc = desc;
        h->strong = (uint8_t)strong;
    }
}

/* 把事务数据里的 binder 对象在发送方与接收方之间翻译。fds 为本事务随帧到达的 fd 列表。 */
static int translate_objects(pc_binder_proc_t *from, pc_binder_proc_t *to, bd_buf_t *b, uint8_t *data,
                             uint32_t data_size, const uint8_t *offs, uint32_t offs_size, const int *fds,
                             uint32_t nfds, int *out_fds, uint32_t *out_nfds) {
    uint64_t prev_end = 0;
    for (uint32_t k = 0; k + 8 <= offs_size; k += 8) {
        uint64_t off;
        memcpy(&off, offs + k, 8);
        /* 对象偏移须 4 字节对齐、递增不重叠、整体落在数据区内（减法形式避免溢出） */
        _Static_assert(sizeof(struct binder_fd_object) == sizeof(struct flat_binder_object), "object size");
        if ((off & 3u) || off < prev_end || off > data_size ||
            data_size - off < sizeof(struct flat_binder_object))
            return -EINVAL;
        prev_end = off + sizeof(struct flat_binder_object);
        struct binder_object_header hdr;
        memcpy(&hdr, data + off, sizeof hdr);
        switch (hdr.type) {
        case BINDER_TYPE_BINDER:
        case BINDER_TYPE_WEAK_BINDER: {
            struct flat_binder_object o;
            memcpy(&o, data + off, sizeof o);
            pc_binder_node_t *n = bd_node_get(from, o.binder, o.cookie, o.flags, 1);
            if (!n) return -ENOMEM;
            if (to == from) break; /* 同一进程：保持 BINDER */
            pc_binder_ref_t *r = bd_ref_get(to, n, 1);
            if (!r) return -ENOMEM;
            hold_ref(to, b, r, hdr.type == BINDER_TYPE_BINDER);
            o.hdr.type = hdr.type == BINDER_TYPE_BINDER ? BINDER_TYPE_HANDLE : BINDER_TYPE_WEAK_HANDLE;
            o.binder = 0;
            o.handle = r->desc;
            o.cookie = 0;
            memcpy(data + off, &o, sizeof o);
            break;
        }
        case BINDER_TYPE_HANDLE:
        case BINDER_TYPE_WEAK_HANDLE: {
            struct flat_binder_object o;
            memcpy(&o, data + off, sizeof o);
            pc_binder_node_t *n = bd_node_by_ref(from, o.handle);
            if (!n) return -EINVAL;
            if (n->owner == to) {
                /* 回到属主：还原成 BINDER */
                o.hdr.type = hdr.type == BINDER_TYPE_HANDLE ? BINDER_TYPE_BINDER : BINDER_TYPE_WEAK_BINDER;
                o.binder = n->ptr;
                o.cookie = n->cookie;
            } else {
                pc_binder_ref_t *r = bd_ref_get(to, n, 1);
                if (!r) return -ENOMEM;
                hold_ref(to, b, r, hdr.type == BINDER_TYPE_HANDLE);
                o.handle = r->desc;
            }
            memcpy(data + off, &o, sizeof o);
            break;
        }
        case BINDER_TYPE_FD: {
            if (*out_nfds >= nfds || *out_nfds >= BD_MAX_FDS) return -EINVAL;
            out_fds[*out_nfds] = fds[*out_nfds];
            (*out_nfds)++;
            /* fd 号由接收端引擎回填 */
            break;
        }
        case BINDER_TYPE_FDA:
        case BINDER_TYPE_PTR:
            return -EINVAL; /* SG/FDA/PTR 不支持 */
        default:
            return -EINVAL;
        }
    }
    return 0;
}

/* 选择接收线程：同步嵌套回调优先投递给目标进程事务栈上的等待线程 */
/* 空闲 looper：优先正阻塞在读上的线程；其次是尚未读、且没有待取数据的线程（servicemanager 用 epoll） */
static bd_thread_t *idle_looper(pc_binder_proc_t *to) {
    for (int i = 0; i < to->nthreads; i++) {
        bd_thread_t *t = to->threads[i];
        if (t && t->looper && !t->txn_stack && t->waiting) return t;
    }
    for (int i = 0; i < to->nthreads; i++) {
        bd_thread_t *t = to->threads[i];
        if (t && t->looper && !t->txn_stack && !t->out_len) return t;
    }
    return 0;
}

/* 同步调用沿事务链找目标进程里正在等回复的线程（嵌套回调）；否则挑空闲 looper。返回 0 表示需排队 */
static bd_thread_t *pick_thread(pc_binder_proc_t *to, bd_thread_t *from) {
    for (pc_binder_txn_t *y = from ? from->txn_stack : 0; y; y = y->from_parent) {
        if (y->from_proc != to) continue;
        for (int i = 0; i < to->nthreads; i++)
            if (to->threads[i] && to->threads[i]->tid == y->from_tid) return to->threads[i];
    }
    return idle_looper(to);
}

/* 把暂存的 BR（及 fd）交给线程；放不下时关闭 fd，避免泄漏 */
static void emit(pc_binder_txn_t *x, bd_thread_t *t) {
    int ok = bd_out_mem(t, x->br, x->br_len) == 0;
    for (uint32_t i = 0; i < x->br_nfds; i++) {
        if (ok && t->out_nfds < BD_MAX_FDS) t->out_fds[t->out_nfds++] = x->br_fds[i];
        else close(x->br_fds[i]);
    }
    x->br_nfds = 0;
}

static void br_put(pc_binder_txn_t *x, const void *p, size_t n) {
    if (x->br_len + n > sizeof x->br) return;
    memcpy(x->br + x->br_len, p, n);
    x->br_len += (uint32_t)n;
}

/* 有线程就直接投递（同步事务压入其事务栈），没有就挂到目标进程待办队列。oneway 投递后释放 x */
static void post(pc_binder_txn_t *x, bd_thread_t *tt) {
    int async = (x->flags & TF_ONE_WAY) != 0;
    if (!tt) {
        pc_binder_proc_t *to = x->to_proc;
        x->qnext = 0;
        if (to->todo_tail) to->todo_tail->qnext = x; else to->todo_head = x;
        to->todo_tail = x;
        return;
    }
    if (!async) {
        x->to_parent = tt->txn_stack;
        tt->txn_stack = x;
    }
    emit(x, tt);
    if (async) free(x);
    bd_reply_thread(tt);
}

void bd_deliver_pending(pc_binder_proc_t *p) {
    while (p && p->used && p->todo_head) {
        bd_thread_t *tt = idle_looper(p);
        if (!tt) return;
        pc_binder_txn_t *x = p->todo_head;
        p->todo_head = x->qnext;
        if (!p->todo_head) p->todo_tail = 0;
        x->qnext = 0;
        post(x, tt);
    }
}

/* 进程死亡：队列里发给它的同步调用回 BR_DEAD_REPLY；它发出、尚在别处排队的事务断开发送方 */
void bd_txn_proc_died(pc_binder_proc_t *p) {
    pc_binder_txn_t *x = p->todo_head;
    p->todo_head = p->todo_tail = 0;
    while (x) {
        pc_binder_txn_t *nx = x->qnext;
        for (uint32_t i = 0; i < x->br_nfds; i++) close(x->br_fds[i]);
        pc_binder_proc_t *f = x->from_proc;
        if (!(x->flags & TF_ONE_WAY) && f && f != p && f->used) {
            for (int i = 0; i < f->nthreads; i++) {
                bd_thread_t *t = f->threads[i];
                if (!t || t->tid != x->from_tid || t->txn_stack != x) continue;
                t->txn_stack = x->from_parent;
                bd_out_u32(t, BR_DEAD_REPLY);
                bd_reply_thread(t);
            }
        }
        free(x);
        x = nx;
    }
    for (int i = 0; i < 256; i++) {
        pc_binder_proc_t *q = bd_proc_iter(i);
        if (!q || !q->used || q == p) continue;
        for (x = q->todo_head; x; x = x->qnext)
            if (x->from_proc == p) x->from_proc = 0;
    }
}

/* 拷入接收缓冲、翻译对象并生成 BR（存于 x->br）；返回 0 成功。
 * 成功时事务用到的 fd 转归 x->br_fds，原数组对应项置 -1；失败时 fd 仍归调用方。 */
static int deliver_txn(pc_binder_txn_t *x, const uint8_t *data, const uint8_t *offs,
                       int *fds, uint32_t nfds) {
    pc_binder_proc_t *to = x->to_proc;
    int async = (x->flags & TF_ONE_WAY) != 0;
    /* 回复不带 secctx；只有发往声明了 TXN_SECURITY_CTX 节点的事务带 */
    int secctx = x->target && (x->target->flags & FLAT_BINDER_FLAG_TXN_SECURITY_CTX) && !async &&
                 x->from_proc != to && x->code != 0 ? 1 : 0;
    static const char ctx[] = "u:r:shell:s0";
    bd_buf_t *b;
    /* secctx 字符串放在 offsets 之后，分配时必须为它留出空间 */
    int r = bd_buf_alloc(to, x->data_size, x->offs_size + (secctx ? align8(sizeof ctx) + 8u : 0u), async, &b);
    if (r) return r;
    uint8_t *dst = (uint8_t *)to->srv_map + b->off;
    if (x->data_size) memcpy(dst, data, x->data_size);
    uint32_t doff = align8(x->data_size);
    if (x->offs_size) memcpy(dst + doff, offs, x->offs_size);
    int ofds[BD_MAX_FDS];
    uint32_t onfds = 0;
    r = translate_objects(x->from_proc, to, b, dst, x->data_size, dst + doff, x->offs_size, fds, nfds, ofds, &onfds);
    if (r) { bd_buf_free(to, b->off); return r; }
    if (async) b->async_node = x->target;
    x->buf_off = b->off;

    struct binder_transaction_data tr;
    memset(&tr, 0, sizeof tr);
    tr.target.ptr = x->target ? x->target->ptr : 0;
    tr.cookie = x->target ? x->target->cookie : 0;
    tr.code = x->code;
    tr.flags = x->flags;
    tr.sender_pid = (int32_t)x->sender_vpid;
    tr.sender_euid = x->sender_vuid;
    tr.data_size = x->data_size;
    tr.offsets_size = x->offs_size;
    tr.data.ptr.buffer = to->guest_map_base + b->off;
    tr.data.ptr.offsets = to->guest_map_base + b->off + doff;
    if (x->target == 0) { /* 回复：target 为空 */
        tr.target.ptr = 0;
        tr.cookie = 0;
    }
    uint32_t cmd = x->code == 0xffffffffu ? BR_REPLY : (secctx ? BR_TRANSACTION_SEC_CTX : BR_TRANSACTION);
    x->br_len = 0;
    br_put(x, &cmd, sizeof cmd);
    br_put(x, &tr, sizeof tr);
    if (secctx) {
        /* secctx 字符串放在 offsets 之后并 8 字节对齐 */
        uint32_t soff = b->off + align8(doff + x->offs_size);
        if (soff + sizeof ctx <= b->off + b->size) {
            memcpy((uint8_t *)to->srv_map + soff, ctx, sizeof ctx);
            uint64_t a = to->guest_map_base + soff;
            br_put(x, &a, 8);
        } else {
            uint64_t a = 0;
            br_put(x, &a, 8);
        }
    }
    for (uint32_t i = 0; i < onfds; i++) {
        x->br_fds[i] = ofds[i];
        fds[i] = -1; /* 所有权转给事务 */
    }
    x->br_nfds = onfds;
    g_bd_stats.fd_passed += onfds;
    return 0;
}

/* 发送 BR_TRANSACTION_COMPLETE 给发送线程 */
static void complete(bd_thread_t *t) { bd_out_u32(t, BR_TRANSACTION_COMPLETE); }

static void fail_reply(bd_thread_t *t, uint32_t br) {
    complete(t);
    bd_out_u32(t, br);
    g_bd_stats.txn_failed++;
}

/* 处理 BC_TRANSACTION / BC_REPLY。返回 -EINVAL 表示长度非法，整个写缓冲无法继续解析 */
static int do_transaction(bd_thread_t *t, int is_reply, const struct binder_transaction_data *tr,
                          const uint8_t *arena, uint64_t data_off, uint64_t data_cap, uint64_t *consumed_data,
                          int *fds, uint32_t nfds, uint32_t *fd_used) {
    pc_binder_proc_t *from = t->proc;
    /* 先各自限幅再相加，避免 64 位回绕 */
    if (tr->data_size > PC_BW_MAP_SIZE || tr->offsets_size > PC_BW_MAP_SIZE || (tr->offsets_size & 7u) ||
        data_off > data_cap || tr->data_size + tr->offsets_size > data_cap - data_off) {
        fail_reply(t, BR_FAILED_REPLY);
        return -EINVAL;
    }
    const uint8_t *data = arena + data_off;
    const uint8_t *offs = data + tr->data_size;
    *consumed_data = (tr->data_size + tr->offsets_size + 7u) & ~7ull;
    /* 本事务携带的 fd 个数：游标先行推进，任何失败路径都不会让后续事务拿错 fd */
    uint32_t txn_fds = 0;
    for (uint64_t k = 0; k + 8 <= tr->offsets_size; k += 8) {
        uint64_t oo;
        memcpy(&oo, offs + k, 8);
        if (oo > tr->data_size || tr->data_size - oo < sizeof(struct binder_fd_object)) continue;
        struct binder_object_header oh;
        memcpy(&oh, data + oo, sizeof oh);
        if (oh.type == BINDER_TYPE_FD) txn_fds++;
    }
    if (txn_fds > nfds - *fd_used) { fail_reply(t, BR_FAILED_REPLY); return 0; }
    int *tfds = fds + *fd_used;
    *fd_used += txn_fds;

    pc_binder_txn_t *x = calloc(1, sizeof *x);
    if (!x) { fail_reply(t, BR_FAILED_REPLY); return 0; }
    x->from_proc = from;
    x->from_tid = t->tid;
    x->code = tr->code;
    x->flags = tr->flags;
    x->sender_vpid = (uint32_t)from->vpid;
    x->sender_vuid = from->vuid;
    x->data_size = (uint32_t)tr->data_size;
    x->offs_size = (uint32_t)tr->offsets_size;

    if (is_reply) {
        /* 回复：目标是当前线程事务栈顶的发起方 */
        pc_binder_txn_t *orig = t->txn_stack;
        if (!orig) { free(x); fail_reply(t, BR_FAILED_REPLY); return 0; }
        t->txn_stack = orig->to_parent;
        x->to_proc = orig->from_proc;
        x->target = 0;
        x->code = 0xffffffffu; /* 标记为回复 */
        if (!x->to_proc || !x->to_proc->used) { free(x); complete(t); bd_txn_free(orig); return 0; }
        bd_thread_t *rt = 0;
        for (int i = 0; i < x->to_proc->nthreads; i++)
            if (x->to_proc->threads[i] && x->to_proc->threads[i]->tid == orig->from_tid) rt = x->to_proc->threads[i];
        /* 回复方弹出后，发起线程的等待栈也弹出（必须在释放 orig 之前读取） */
        if (rt && rt->txn_stack) rt->txn_stack = rt->txn_stack->from_parent;
        bd_txn_free(orig);
        if (!rt) { free(x); fail_reply(t, BR_DEAD_REPLY); return 0; }
        int r = deliver_txn(x, data, offs, tfds, txn_fds);
        if (r) { free(x); fail_reply(t, BR_FAILED_REPLY); return 0; }
        complete(t);
        g_bd_stats.txn_total++;
        emit(x, rt);
        bd_reply_thread(rt);
        free(x);
        return 0;
    }

    pc_binder_node_t *n = bd_node_by_ref(from, tr->target.handle);
    if (!n || !n->owner || !n->owner->used || !n->owner->nthreads) { free(x); fail_reply(t, BR_DEAD_REPLY); return 0; }
    x->target = n;
    x->to_proc = n->owner;
    int async = (tr->flags & TF_ONE_WAY) != 0;

    if (x->to_proc->frozen && !async) { free(x); fail_reply(t, BR_FROZEN_REPLY); return 0; }
    if (async) g_bd_stats.oneway_total++;

    bd_thread_t *tt = async ? idle_looper(x->to_proc) : pick_thread(x->to_proc, t);
    /* 发送时即拷贝并翻译（与内核一致）：排队期间发送方退出也不受影响，fd 由事务持有 */
    int r = deliver_txn(x, data, offs, tfds, txn_fds);
    if (r) { free(x); fail_reply(t, BR_FAILED_REPLY); return 0; }
    complete(t);
    g_bd_stats.txn_total++;
    if (async) {
        if (n->has_async_in_flight) {
            /* 串行：挂到节点队列，等上一条 BC_FREE_BUFFER 后派发 */
            x->qnext = 0;
            if (n->async_tail) n->async_tail->qnext = x; else n->async_head = x;
            n->async_tail = x;
            return 0;
        }
        n->has_async_in_flight = 1;
    } else {
        /* 发送线程等待回复；目标线程在 post/派发时压栈 */
        x->from_parent = t->txn_stack;
        t->txn_stack = x;
    }
    post(x, tt);
    return 0;
}

/* oneway 缓冲释放后，派发同一节点的下一条排队事务 */
static void async_next(pc_binder_proc_t *p, pc_binder_node_t *n) {
    n->has_async_in_flight = 0;
    pc_binder_txn_t *x = n->async_head;
    if (!x) return;
    n->async_head = x->qnext;
    if (!n->async_head) n->async_tail = 0;
    x->qnext = 0;
    n->has_async_in_flight = 1;
    post(x, idle_looper(p));
}

int bd_handle_write(bd_thread_t *t, const uint8_t *bc, uint32_t bc_len, const uint8_t *arena_data,
                    uint64_t data_cap, int *fds, uint32_t nfds) {
    uint32_t p = 0;
    uint64_t doff = 0;
    uint32_t fd_used = 0;
    pc_binder_proc_t *proc = t->proc;
    while (bc_len - p >= 4) {
        uint32_t cmd;
        memcpy(&cmd, bc + p, 4);
        p += 4;
        uint32_t sz = _IOC_SIZE(cmd);
        if (sz > bc_len - p) return -EINVAL;
        const uint8_t *a = bc + p;
        switch (cmd) {
        case BC_TRANSACTION:
        case BC_REPLY: {
            struct binder_transaction_data tr;
            if (sz < sizeof tr) return -EINVAL;
            memcpy(&tr, a, sizeof tr);
            uint64_t consumed = 0;
            /* arena_data 指向数据区起点；第 N 个事务的数据紧随前几个事务之后 */
            int r = do_transaction(t, cmd == BC_REPLY, &tr, arena_data, doff, data_cap, &consumed,
                                   fds, nfds, &fd_used);
            if (r) return r;
            doff += consumed;
            break;
        }
        case BC_TRANSACTION_SG:
        case BC_REPLY_SG:
            fail_reply(t, BR_FAILED_REPLY);
            break;
        case BC_FREE_BUFFER: {
            uint64_t ptr;
            memcpy(&ptr, a, 8);
            if (ptr >= proc->guest_map_base && ptr - proc->guest_map_base < proc->map_len) {
                uint32_t off = (uint32_t)(ptr - proc->guest_map_base);
                pc_binder_node_t *an = 0;
                for (bd_buf_t *b = proc->bufs; b; b = b->next) if (b->off == off) an = b->async_node;
                bd_buf_free(proc, off);
                if (an) async_next(proc, an);
            }
            break;
        }
        case BC_INCREFS: case BC_ACQUIRE: case BC_RELEASE: case BC_DECREFS: {
            uint32_t desc;
            memcpy(&desc, a, 4);
            if (cmd == BC_ACQUIRE || cmd == BC_INCREFS) bd_ref_inc(proc, desc, cmd == BC_ACQUIRE);
            else bd_ref_dec(proc, desc, cmd == BC_RELEASE);
            break;
        }
        case BC_INCREFS_DONE: case BC_ACQUIRE_DONE:
            break;
        case BC_REGISTER_LOOPER:
            t->looper = 1;
            break;
        case BC_ENTER_LOOPER:
            t->looper = 1;
            break;
        case BC_EXIT_LOOPER:
            t->looper = 0;
            break;
        case BC_REQUEST_DEATH_NOTIFICATION: {
            struct binder_handle_cookie hc;
            memcpy(&hc, a, sizeof hc);
            bd_death_request(t, hc.handle, hc.cookie);
            break;
        }
        case BC_CLEAR_DEATH_NOTIFICATION: {
            struct binder_handle_cookie hc;
            memcpy(&hc, a, sizeof hc);
            bd_death_clear(t, hc.handle, hc.cookie);
            break;
        }
        case BC_DEAD_BINDER_DONE: {
            uint64_t cookie;
            memcpy(&cookie, a, 8);
            bd_death_done(t, cookie);
            break;
        }
        default:
            break;
        }
        p += sz;
    }
    return 0;
}

