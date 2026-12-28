/* PhantomCore Phase 4 (M4-2b): :hw_bridge 宿主通知代理与受控 Intent 桥接通道（PC_CH_BRIDGE = 6）
 * 安全红线：
 *  1. 全部协议字段与白名单在 C 层先校验并限流（<=5/s、<=16 活跃），拒收后绝不回调 Java。
 *  2. 文本以原始 UTF-8 byte[] 跨 JNI 传递，避免 4 字节 Emoji 触发 Modified-UTF-8 异常。
 */
#include <errno.h>
#include <jni.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include "hw_priv.h"

static void send_bridge_reply(int conn_fd, uint32_t seq, uint32_t session_id, uint16_t kind_or_op,
                              int32_t rc) {
    pc_bridge_reply_t rep;
    memset(&rep, 0, sizeof rep);
    rep.session_id = session_id;
    rep.op = kind_or_op;
    rep.accepted = (rc == PC_HW_OK) ? 1u : 0u;
    rep.err_code = rc;
    (void)hw_send_msg(conn_fd, PC_CH_BRIDGE, PC_BRIDGE_REPLY, seq, rc, &rep, sizeof rep, NULL, 0);
}

static jbyteArray make_jbytes(JNIEnv *env, const uint8_t *src, uint32_t len) {
    jbyteArray arr = (*env)->NewByteArray(env, (jsize)len);
    if (!arr) return NULL;
    if (len > 0u && src) {
        (*env)->SetByteArrayRegion(env, arr, 0, (jsize)len, (const jbyte *)src);
    }
    return arr;
}

static int call_java_notify_post(pc_hw_server_t *srv, uint32_t session_id, uint32_t notify_id,
                                 const uint8_t *title, uint32_t title_len,
                                 const uint8_t *body, uint32_t body_len) {
    if (!srv->service_ref) return PC_HW_E_DEVICE;
    int detached = 0;
    JNIEnv *env = hw_attach_env(&detached);
    if (!env) return PC_HW_E_DEVICE;
    int rc = PC_HW_E_DEVICE;
    jclass cls = (*env)->GetObjectClass(env, srv->service_ref);
    if (cls) {
        jmethodID mid = (*env)->GetMethodID(env, cls, "onBridgeNotifyPost", "(II[B[B)I");
        jbyteArray jt = make_jbytes(env, title, title_len);
        jbyteArray jb = make_jbytes(env, body, body_len);
        if (mid && jt && jb) {
            rc = (int)(*env)->CallIntMethod(env, srv->service_ref, mid,
                                            (jint)session_id, (jint)notify_id, jt, jb);
            if ((*env)->ExceptionCheck(env)) {
                (*env)->ExceptionClear(env);
                rc = PC_HW_E_DEVICE;
            }
        }
        if (jt) (*env)->DeleteLocalRef(env, jt);
        if (jb) (*env)->DeleteLocalRef(env, jb);
        (*env)->DeleteLocalRef(env, cls);
    }
    hw_detach_env(detached);
    return rc;
}

static int call_java_notify_cancel(pc_hw_server_t *srv, uint32_t session_id, uint32_t notify_id) {
    if (!srv->service_ref) return PC_HW_E_DEVICE;
    int detached = 0;
    JNIEnv *env = hw_attach_env(&detached);
    if (!env) return PC_HW_E_DEVICE;
    int rc = PC_HW_E_DEVICE;
    jclass cls = (*env)->GetObjectClass(env, srv->service_ref);
    if (cls) {
        jmethodID mid = (*env)->GetMethodID(env, cls, "onBridgeNotifyCancel", "(II)I");
        if (mid) {
            rc = (int)(*env)->CallIntMethod(env, srv->service_ref, mid,
                                            (jint)session_id, (jint)notify_id);
            if ((*env)->ExceptionCheck(env)) {
                (*env)->ExceptionClear(env);
                rc = PC_HW_E_DEVICE;
            }
        }
        (*env)->DeleteLocalRef(env, cls);
    }
    hw_detach_env(detached);
    return rc;
}

static int call_java_intent_open(pc_hw_server_t *srv, uint32_t session_id,
                                 const uint8_t *uri, uint32_t uri_len) {
    if (!srv->service_ref) return PC_HW_E_DEVICE;
    int detached = 0;
    JNIEnv *env = hw_attach_env(&detached);
    if (!env) return PC_HW_E_DEVICE;
    int rc = PC_HW_E_DEVICE;
    jclass cls = (*env)->GetObjectClass(env, srv->service_ref);
    if (cls) {
        jmethodID mid = (*env)->GetMethodID(env, cls, "onBridgeIntentOpen", "(I[B)I");
        jbyteArray ju = make_jbytes(env, uri, uri_len);
        if (mid && ju) {
            rc = (int)(*env)->CallIntMethod(env, srv->service_ref, mid, (jint)session_id, ju);
            if ((*env)->ExceptionCheck(env)) {
                (*env)->ExceptionClear(env);
                rc = PC_HW_E_DEVICE;
            }
        }
        if (ju) (*env)->DeleteLocalRef(env, ju);
        (*env)->DeleteLocalRef(env, cls);
    }
    hw_detach_env(detached);
    return rc;
}

static int call_java_intent_share(pc_hw_server_t *srv, uint32_t session_id,
                                  const uint8_t *path, uint32_t path_len,
                                  const uint8_t *mime, uint32_t mime_len) {
    if (!srv->service_ref) return PC_HW_E_DEVICE;
    int detached = 0;
    JNIEnv *env = hw_attach_env(&detached);
    if (!env) return PC_HW_E_DEVICE;
    int rc = PC_HW_E_DEVICE;
    jclass cls = (*env)->GetObjectClass(env, srv->service_ref);
    if (cls) {
        jmethodID mid = (*env)->GetMethodID(env, cls, "onBridgeIntentShare", "(I[B[B)I");
        jbyteArray jp = make_jbytes(env, path, path_len);
        jbyteArray jm = make_jbytes(env, mime, mime_len);
        if (mid && jp && jm) {
            rc = (int)(*env)->CallIntMethod(env, srv->service_ref, mid,
                                            (jint)session_id, jp, jm);
            if ((*env)->ExceptionCheck(env)) {
                (*env)->ExceptionClear(env);
                rc = PC_HW_E_DEVICE;
            }
        }
        if (jp) (*env)->DeleteLocalRef(env, jp);
        if (jm) (*env)->DeleteLocalRef(env, jm);
        (*env)->DeleteLocalRef(env, cls);
    }
    hw_detach_env(detached);
    return rc;
}

void hw_bridge_handle_conn(pc_hw_server_t *srv, int conn_fd,
                           const pc_hw_hdr_t *first_h, const uint8_t *first_buf,
                           int *first_fds, uint32_t first_nfds) {
    (void)first_buf;
    for (uint32_t i = 0u; i < first_nfds; i++) if (first_fds[i] >= 0) close(first_fds[i]);
    if (!first_h || first_h->type != PC_HW_OPEN || first_h->len != 0u) {
        (void)hw_send_msg(conn_fd, PC_CH_BRIDGE, PC_HW_ERROR, first_h ? first_h->seq : 0u,
                          PC_HW_E_PROTO, NULL, 0u, NULL, 0u);
        return;
    }
    if (hw_send_msg(conn_fd, PC_CH_BRIDGE, PC_HW_OPENED, first_h->seq, PC_HW_OK,
                    NULL, 0u, NULL, 0u) != 0) {
        return;
    }

    uint8_t buf[PC_HW_MAX_MSG];
    while (!atomic_load(&srv->stop)) {
        pc_hw_hdr_t h;
        int rx_fds[PC_HW_MAX_FDS];
        uint32_t rx_nfds = 0u;
        ssize_t n = hw_recv_msg(conn_fd, &h, buf, sizeof buf, rx_fds, PC_HW_MAX_FDS, &rx_nfds);
        if (n <= 0) break;
        for (uint32_t i = 0u; i < rx_nfds; i++) if (rx_fds[i] >= 0) close(rx_fds[i]);
        atomic_fetch_add(&srv->total_msgs, 1u);

        if (h.type == PC_BRIDGE_NOTIFY_POST) {
            if (h.len < sizeof(pc_bridge_notify_t)) {
                atomic_fetch_add(&srv->total_errors, 1u);
                send_bridge_reply(conn_fd, h.seq, 0u, h.type, PC_HW_E_SIZE);
                continue;
            }
            pc_bridge_notify_t req;
            memcpy(&req, buf, sizeof req);
            const uint8_t *payload = buf + sizeof req;
            int vrc = pc_bridge_validate_notify(&req, payload, h.len, 0);
            if (vrc != PC_HW_OK) {
                atomic_fetch_add(&srv->total_errors, 1u);
                send_bridge_reply(conn_fd, h.seq, req.session_id, h.type, vrc);
                continue;
            }
            int inserted_slot = -1;
            pthread_mutex_lock(&srv->bridge_lock);
            int lrc = pc_bridge_notif_try_post(&srv->bridge_lim, req.session_id, req.notify_id,
                                               hw_mono_ns(), &inserted_slot);
            pthread_mutex_unlock(&srv->bridge_lock);
            if (lrc != PC_HW_OK) {
                atomic_fetch_add(&srv->total_errors, 1u);
                send_bridge_reply(conn_fd, h.seq, req.session_id, h.type, lrc);
                continue;
            }
            int jrc = call_java_notify_post(srv, req.session_id, req.notify_id,
                                            payload, req.title_len,
                                            payload + req.title_len, req.body_len);
            if (jrc != PC_HW_OK && inserted_slot >= 0) {
                pthread_mutex_lock(&srv->bridge_lock);
                pc_bridge_notif_rollback(&srv->bridge_lim, req.session_id, inserted_slot);
                pthread_mutex_unlock(&srv->bridge_lock);
            }
            if (jrc != PC_HW_OK) atomic_fetch_add(&srv->total_errors, 1u);
            send_bridge_reply(conn_fd, h.seq, req.session_id, h.type, jrc);
        } else if (h.type == PC_BRIDGE_NOTIFY_CANCEL) {
            if (h.len != sizeof(pc_bridge_notify_t)) {
                atomic_fetch_add(&srv->total_errors, 1u);
                send_bridge_reply(conn_fd, h.seq, 0u, h.type, PC_HW_E_SIZE);
                continue;
            }
            pc_bridge_notify_t req;
            memcpy(&req, buf, sizeof req);
            int vrc = pc_bridge_validate_notify(&req, NULL, h.len, 1);
            if (vrc != PC_HW_OK) {
                atomic_fetch_add(&srv->total_errors, 1u);
                send_bridge_reply(conn_fd, h.seq, req.session_id, h.type, vrc);
                continue;
            }
            pthread_mutex_lock(&srv->bridge_lock);
            (void)pc_bridge_notif_cancel(&srv->bridge_lim, req.session_id, req.notify_id);
            pthread_mutex_unlock(&srv->bridge_lock);
            int jrc = call_java_notify_cancel(srv, req.session_id, req.notify_id);
            if (jrc != PC_HW_OK) atomic_fetch_add(&srv->total_errors, 1u);
            send_bridge_reply(conn_fd, h.seq, req.session_id, h.type, jrc);
        } else if (h.type == PC_BRIDGE_INTENT_OPEN || h.type == PC_BRIDGE_INTENT_SHARE) {
            if (h.len < sizeof(pc_bridge_intent_t)) {
                atomic_fetch_add(&srv->total_errors, 1u);
                send_bridge_reply(conn_fd, h.seq, 0u, h.type, PC_HW_E_SIZE);
                continue;
            }
            pc_bridge_intent_t req;
            memcpy(&req, buf, sizeof req);
            uint16_t want_kind = (h.type == PC_BRIDGE_INTENT_OPEN)
                                 ? (uint16_t)PC_BRIDGE_KIND_OPEN_URI
                                 : (uint16_t)PC_BRIDGE_KIND_SHARE_FILE;
            const uint8_t *payload = buf + sizeof req;
            int vrc = (req.kind != want_kind) ? PC_HW_E_PROTO
                                              : pc_bridge_validate_intent(&req, payload, h.len);
            if (vrc != PC_HW_OK) {
                atomic_fetch_add(&srv->total_errors, 1u);
                send_bridge_reply(conn_fd, h.seq, req.session_id, h.type, vrc);
                continue;
            }
            int jrc = (h.type == PC_BRIDGE_INTENT_OPEN)
                      ? call_java_intent_open(srv, req.session_id, payload, req.uri_len)
                      : call_java_intent_share(srv, req.session_id, payload, req.uri_len,
                                               payload + req.uri_len, req.mime_len);
            if (jrc != PC_HW_OK) atomic_fetch_add(&srv->total_errors, 1u);
            send_bridge_reply(conn_fd, h.seq, req.session_id, h.type, jrc);
        } else if (h.type == PC_HW_STATS) {
            pc_hw_stats_t st;
            st.open_fds = hw_count_open_fds();
            st.active_conns = atomic_load(&srv->active_conns);
            st.total_msgs = atomic_load(&srv->total_msgs);
            st.total_errors = atomic_load(&srv->total_errors);
            (void)hw_send_msg(conn_fd, PC_CH_BRIDGE, PC_HW_STATS, h.seq, PC_HW_OK,
                              &st, sizeof st, NULL, 0u);
        } else if (h.type == PC_HW_CLOSE) {
            (void)hw_send_msg(conn_fd, PC_CH_BRIDGE, PC_HW_CLOSE, h.seq, PC_HW_OK,
                              NULL, 0u, NULL, 0u);
            break;
        } else {
            atomic_fetch_add(&srv->total_errors, 1u);
            send_bridge_reply(conn_fd, h.seq, 0u, h.type, PC_HW_E_UNSUPPORTED);
        }
    }
}
