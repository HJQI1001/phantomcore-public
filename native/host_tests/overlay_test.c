/* PhantomCore M3-1a 宿主单测：验证 pc_overlay.h 规则解析、三层优先级、Whiteout、Opaque、UID 隔离与 maps 过滤 */
#include <assert.h>
#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>
#include "pc/pc_overlay.h"

static void write_file(const char *path, const char *content) {
    FILE *fp = fopen(path, "w");
    assert(fp != NULL);
    fputs(content, fp);
    fclose(fp);
}

/* 简化的宿主侧层解析复核函数，验证与 overlay.c 同样的优先级与 Whiteout 语义 */
static int sim_resolve(const pc_ovl_cfg_t *cfg, uint32_t vuid, const char *gpath, char *out, size_t cap) {
    char wh_g[512], wh_h[1024], h[1024];
    for (uint32_t i = 0; i < cfg->n_layers; i++) {
        if (!pc_ovl_layer_visible(cfg, i, vuid)) continue;
        const pc_ovl_layer_t *ly = &cfg->layers[i];
        struct stat st;
        if (ly->kind != PC_OVL_LAYER_BASE &&
            pc_ovl_make_wh_path(gpath, wh_g, sizeof(wh_g)) == 0 &&
            pc_ovl_join_host(ly->host_root, ly->root_len, wh_g, wh_h, sizeof(wh_h)) == 0 &&
            lstat(wh_h, &st) == 0) {
            return -ENOENT;
        }
        if (pc_ovl_join_host(ly->host_root, ly->root_len, gpath, h, sizeof(h)) == 0 &&
            lstat(h, &st) == 0) {
            snprintf(out, cap, "%s", h);
            return 0;
        }
        if (ly->kind != PC_OVL_LAYER_BASE) {
            /* 检查父目录 opaque 标记 */
            const char *sl = strrchr(gpath, '/');
            if (sl && sl != gpath) {
                char pdir[512], opq_g[512], opq_h[1024];
                size_t pl = (size_t)(sl - gpath);
                memcpy(pdir, gpath, pl);
                pdir[pl] = '\0';
                if (pc_ovl_make_opq_path(pdir, opq_g, sizeof(opq_g)) == 0 &&
                    pc_ovl_join_host(ly->host_root, ly->root_len, opq_g, opq_h, sizeof(opq_h)) == 0 &&
                    lstat(opq_h, &st) == 0) {
                    return -ENOENT;
                }
            }
        }
    }
    return -ENOENT;
}

static void read_first_line(const char *path, char *buf, size_t cap) {
    FILE *fp = fopen(path, "r");
    assert(fp != NULL);
    assert(fgets(buf, (int)cap, fp) != NULL);
    fclose(fp);
}

int main(void) {
    /* 1. Whiteout 与 Opaque 路径辅助 */
    char tmp[512];
    assert(pc_ovl_is_whiteout_name(".wh.foo") == 1);
    assert(pc_ovl_is_whiteout_name("foo") == 0);
    assert(pc_ovl_is_opaque_name(".wh..wh..opq") == 1);
    assert(pc_ovl_make_wh_path("/system/bin/app", tmp, sizeof(tmp)) == 0);
    assert(strcmp(tmp, "/system/bin/.wh.app") == 0);
    assert(pc_ovl_make_wh_path("/foo", tmp, sizeof(tmp)) == 0);
    assert(strcmp(tmp, "/.wh.foo") == 0);
    assert(pc_ovl_make_wh_path("/", tmp, sizeof(tmp)) != 0);
    assert(pc_ovl_make_opq_path("/system/etc", tmp, sizeof(tmp)) == 0);
    assert(strcmp(tmp, "/system/etc/.wh..wh..opq") == 0);
    assert(pc_ovl_make_opq_path("/", tmp, sizeof(tmp)) == 0);
    assert(strcmp(tmp, "/.wh..wh..opq") == 0);

    /* 2. 配置解析与三层顺序（mod2 > mod1 > upper > base） */
    const char *cfg_txt =
        "# 测试配置\n"
        "module=/tmp/pc_m2/\n"
        "module=/tmp/pc_m1\n"
        "upper=/tmp/pc_upper/\n"
        "umount_uid=10042\n";
    pc_ovl_cfg_t cfg;
    assert(pc_ovl_parse_cfg_text(cfg_txt, strlen(cfg_txt), "/tmp/pc_base/", &cfg) == 0);
    assert(cfg.enabled == 1);
    assert(cfg.n_layers == 4u);
    assert(cfg.layers[0].kind == PC_OVL_LAYER_MODULE && strcmp(cfg.layers[0].host_root, "/tmp/pc_m2") == 0);
    assert(cfg.layers[1].kind == PC_OVL_LAYER_MODULE && strcmp(cfg.layers[1].host_root, "/tmp/pc_m1") == 0);
    assert(cfg.layers[2].kind == PC_OVL_LAYER_UPPER && strcmp(cfg.layers[2].host_root, "/tmp/pc_upper") == 0);
    assert(cfg.layers[3].kind == PC_OVL_LAYER_BASE && strcmp(cfg.layers[3].host_root, "/tmp/pc_base") == 0);
    assert(cfg.has_upper == 1 && cfg.upper_idx == 2u);
    assert(pc_ovl_uid_is_umounted(&cfg, 10042u) == 1);
    assert(pc_ovl_uid_is_umounted(&cfg, 2000u) == 0);
    assert(pc_ovl_layer_visible(&cfg, 0u, 10042u) == 0);
    assert(pc_ovl_layer_visible(&cfg, 2u, 10042u) == 1);
    assert(pc_ovl_layer_visible(&cfg, 3u, 10042u) == 1);

    /* 3. 前缀剥离与 maps 行过滤 */
    assert(pc_ovl_strip_host_prefix(&cfg, "/tmp/pc_m1/system/build.prop", tmp, sizeof(tmp)) == 1);
    assert(strcmp(tmp, "/system/build.prop") == 0);
    assert(pc_ovl_strip_host_prefix(&cfg, "/tmp/pc_base", tmp, sizeof(tmp)) == 1);
    assert(strcmp(tmp, "/") == 0);
    assert(pc_ovl_strip_host_prefix(&cfg, "/other/file", tmp, sizeof(tmp)) == 0);

    const char *m_line = "7f0000-7f1000 r-xp 00000000 00:00 1 /tmp/pc_m1/libfoo.so\n";
    const char *u_line = "7f0000-7f1000 r-xp 00000000 00:00 2 /data/app/libphantom_ulx.so\n";
    const char *n_line = "7f0000-7f1000 r-xp 00000000 00:00 3 /system/lib64/libc.so\n";
    assert(pc_ovl_maps_line_hidden(&cfg, m_line, strlen(m_line), 2000u) == 0);
    assert(pc_ovl_maps_line_hidden(&cfg, m_line, strlen(m_line), 10042u) == 1);
    assert(pc_ovl_maps_line_hidden(&cfg, u_line, strlen(u_line), 10042u) == 1);
    assert(pc_ovl_maps_line_hidden(&cfg, n_line, strlen(n_line), 10042u) == 0);

    /* 4. 真实临时目录三层解析仿真 */
    char root[256] = "/tmp/pc-ovl-test-000000";
    snprintf(root, sizeof(root), "/tmp/pc-ovl-test-%ld", (long)getpid());
    char d_m2[300], d_m1[300], d_up[300], d_bs[300], d_opq[320], d_opq_b[320], p[360];
    snprintf(d_m2, sizeof(d_m2), "%s/m2", root);
    snprintf(d_m1, sizeof(d_m1), "%s/m1", root);
    snprintf(d_up, sizeof(d_up), "%s/up", root);
    snprintf(d_bs, sizeof(d_bs), "%s/bs", root);
    snprintf(d_opq, sizeof(d_opq), "%s/opq", d_m1);
    snprintf(d_opq_b, sizeof(d_opq_b), "%s/opq", d_bs);
    mkdir(root, 0700);
    mkdir(d_m2, 0700);
    mkdir(d_m1, 0700);
    mkdir(d_up, 0700);
    mkdir(d_bs, 0700);
    mkdir(d_opq, 0700);
    mkdir(d_opq_b, 0700);

    snprintf(p, sizeof(p), "%s/s.txt", d_m2); write_file(p, "mod2\n");
    snprintf(p, sizeof(p), "%s/s.txt", d_m1); write_file(p, "mod1\n");
    snprintf(p, sizeof(p), "%s/s.txt", d_up); write_file(p, "upper\n");
    snprintf(p, sizeof(p), "%s/s.txt", d_bs); write_file(p, "base\n");
    snprintf(p, sizeof(p), "%s/.wh.hidden.txt", d_m1); write_file(p, "");
    snprintf(p, sizeof(p), "%s/hidden.txt", d_bs); write_file(p, "hidden_base\n");
    snprintf(p, sizeof(p), "%s/.wh..wh..opq", d_opq); write_file(p, "");
    snprintf(p, sizeof(p), "%s/new.txt", d_opq); write_file(p, "opq_new\n");
    snprintf(p, sizeof(p), "%s/old.txt", d_opq_b); write_file(p, "opq_old\n");

    char cfg_real[1200];
    snprintf(cfg_real, sizeof(cfg_real),
             "module=%s\nmodule=%s\nupper=%s\numount_uid=9000\n", d_m2, d_m1, d_up);
    pc_ovl_cfg_t rcfg;
    assert(pc_ovl_parse_cfg_text(cfg_real, strlen(cfg_real), d_bs, &rcfg) == 0);

    char res[1024], line[64];
    assert(sim_resolve(&rcfg, 2000u, "/s.txt", res, sizeof(res)) == 0);
    read_first_line(res, line, sizeof(line));
    assert(strcmp(line, "mod2\n") == 0);
    assert(sim_resolve(&rcfg, 9000u, "/s.txt", res, sizeof(res)) == 0);
    read_first_line(res, line, sizeof(line));
    assert(strcmp(line, "upper\n") == 0);
    assert(sim_resolve(&rcfg, 2000u, "/hidden.txt", res, sizeof(res)) == -ENOENT);
    assert(sim_resolve(&rcfg, 9000u, "/hidden.txt", res, sizeof(res)) == 0);
    assert(sim_resolve(&rcfg, 2000u, "/opq/old.txt", res, sizeof(res)) == -ENOENT);
    assert(sim_resolve(&rcfg, 9000u, "/opq/old.txt", res, sizeof(res)) == 0);
    assert(sim_resolve(&rcfg, 2000u, "/opq/new.txt", res, sizeof(res)) == 0);

    /* 清理临时目录 */
    snprintf(p, sizeof(p), "%s/s.txt", d_m2); unlink(p);
    snprintf(p, sizeof(p), "%s/s.txt", d_m1); unlink(p);
    snprintf(p, sizeof(p), "%s/s.txt", d_up); unlink(p);
    snprintf(p, sizeof(p), "%s/s.txt", d_bs); unlink(p);
    snprintf(p, sizeof(p), "%s/.wh.hidden.txt", d_m1); unlink(p);
    snprintf(p, sizeof(p), "%s/hidden.txt", d_bs); unlink(p);
    snprintf(p, sizeof(p), "%s/.wh..wh..opq", d_opq); unlink(p);
    snprintf(p, sizeof(p), "%s/new.txt", d_opq); unlink(p);
    snprintf(p, sizeof(p), "%s/old.txt", d_opq_b); unlink(p);
    rmdir(d_opq); rmdir(d_opq_b); rmdir(d_m2); rmdir(d_m1); rmdir(d_up); rmdir(d_bs); rmdir(root);

    printf("overlay_test PASS\n");
    return 0;
}
