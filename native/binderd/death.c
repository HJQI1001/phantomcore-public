/* PhantomCore M4: 死亡通知。进程控制连接 EOF 时，遍历其拥有的节点，向注册者派发 BR_DEAD_BINDER。 */
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <linux/android/binder.h>
#include "binderd_priv.h"

pc_binder_proc_t *bd_proc_iter(int i);

void bd_death_request(bd_thread_t *t, uint32_t handle, uint64_t cookie) {
    pc_binder_node_t *n = bd_node_by_ref(t->proc, handle);
    if (!n) return;
    pc_binder_death_t *d = calloc(1, sizeof *d);
    if (!d) return;
    d->cookie = cookie;
    d->watcher = t->proc;
    d->next = n->deaths;
    n->deaths = d;
    if (!n->owner) {
        /* 目标已死：立即通知 */
        bd_out_u32(t, BR_DEAD_BINDER);
        bd_out_mem(t, &cookie, 8);
        d->sent = 1;
        g_bd_stats.death_sent++;
    }
}

void bd_death_clear(bd_thread_t *t, uint32_t handle, uint64_t cookie) {
    pc_binder_node_t *n = bd_node_by_ref(t->proc, handle);
    if (n) {
        pc_binder_death_t **pp = &n->deaths;
        while (*pp) {
            if ((*pp)->cookie == cookie && (*pp)->watcher == t->proc) {
                pc_binder_death_t *d = *pp;
                *pp = d->next;
                free(d);
                break;
            }
            pp = &(*pp)->next;
        }
    }
    bd_out_u32(t, BR_CLEAR_DEATH_NOTIFICATION_DONE);
    bd_out_mem(t, &cookie, 8);
}

void bd_death_done(bd_thread_t *t, uint64_t cookie) { (void)t; (void)cookie; }

static void notify_node_dead(pc_binder_node_t *n) {
    for (pc_binder_death_t *d = n->deaths; d; d = d->next) {
        if (d->sent || !d->watcher || !d->watcher->used) continue;
        /* 优先交给正阻塞在读上的空闲 looper 线程（与内核一致），否则它永远读不到 */
        bd_thread_t *tt = 0;
        for (int i = 0; i < d->watcher->nthreads; i++) {
            bd_thread_t *t = d->watcher->threads[i];
            if (!t) continue;
            if (!tt) tt = t;
            if (t->looper && t->waiting && !t->txn_stack) { tt = t; break; }
        }
        if (!tt) continue;
        bd_out_u32(tt, BR_DEAD_BINDER);
        bd_out_mem(tt, &d->cookie, 8);
        d->sent = 1;
        g_bd_stats.death_sent++;
        bd_reply_thread(tt);
    }
}

/* 进程死亡：其节点标记 owner=NULL 并通知；它持有的引用不单独清理（节点计数随之失效） */
void bd_death_proc_died(pc_binder_proc_t *p) {
    for (pc_binder_node_t *n = p->nodes; n; n = n->next) {
        n->owner = 0;
        notify_node_dead(n);
    }
    if (bd_ctxmgr == p) {
        bd_ctxmgr = 0;
        bd_ctxmgr_node = 0;
    }
}

/* 进程被销毁前：清除它注册的死亡通知、归还它持有的引用、释放它拥有的节点 */
void bd_death_cleanup_proc(pc_binder_proc_t *p) {
    for (int i = 0; i < 256; i++) {
        pc_binder_proc_t *q = bd_proc_iter(i);
        if (!q || !q->used) continue;
        for (pc_binder_node_t *n = q->nodes; n; n = n->next) {
            pc_binder_death_t **pp = &n->deaths;
            while (*pp) {
                if ((*pp)->watcher == p) {
                    pc_binder_death_t *d = *pp;
                    *pp = d->next;
                    free(d);
                } else pp = &(*pp)->next;
            }
        }
    }
    for (uint32_t k = 1; k < PC_BINDER_REFS_MAX; k++) bd_ref_drop(p, k);
    pc_binder_node_t *n = p->nodes;
    while (n) {
        pc_binder_node_t *nx = n->next;
        pc_binder_txn_t *a = n->async_head;
        while (a) {
            pc_binder_txn_t *an = a->qnext;
            for (uint32_t i = 0; i < a->br_nfds; i++) close(a->br_fds[i]);
            free(a);
            a = an;
        }
        n->async_head = n->async_tail = 0;
        /* 其他进程仍持有引用时节点保留（事务回 BR_DEAD_REPLY），最后一个引用释放时回收 */
        bd_node_release(n);
        n = nx;
    }
    p->nodes = 0;
}
