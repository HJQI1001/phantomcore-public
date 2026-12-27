/* PhantomCore M4: 只读统计输出 JSON */
#include <stdio.h>
#include "binderd_priv.h"

void bd_stats_json(char *out, size_t cap) {
    snprintf(out, cap,
             "{\"procs\":%llu,\"nodes\":%llu,\"refs\":%llu,\"open_fds\":%llu,"
             "\"txn_total\":%llu,\"txn_failed\":%llu,\"oneway_total\":%llu,"
             "\"fd_passed\":%llu,\"death_sent\":%llu}\n",
             (unsigned long long)g_bd_stats.procs, (unsigned long long)g_bd_stats.nodes,
             (unsigned long long)g_bd_stats.refs, (unsigned long long)g_bd_stats.open_fds,
             (unsigned long long)g_bd_stats.txn_total, (unsigned long long)g_bd_stats.txn_failed,
             (unsigned long long)g_bd_stats.oneway_total, (unsigned long long)g_bd_stats.fd_passed,
             (unsigned long long)g_bd_stats.death_sent);
}
