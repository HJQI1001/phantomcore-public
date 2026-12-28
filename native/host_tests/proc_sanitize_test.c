/* PhantomCore M5-0a: 宿主机 C17 单元测试 —— /proc 与 uname() 净化（AC-501） */
#include <assert.h>
#include <stdio.h>
#include <string.h>
#include "pc/pc_proc_sanitize.h"

static int mock_hide_zygisk(const char *line, size_t len) {
    return pc_ps_has(line, len, "libpc_zygisk_sample.so");
}

int main(void) {
    /* 1. ABI 尺寸与虚拟设备号最长前缀匹配 */
    assert(sizeof(pc_proc_mount_desc_t) == 96u);
    uint32_t maj = 0u, min = 0u;
    pc_proc_virtual_dev("/system/bin/sh", &maj, &min);
    assert(maj == 253u && min == 0u);
    pc_proc_virtual_dev("/vendor/lib64/egl", &maj, &min);
    assert(maj == 253u && min == 1u);
    pc_proc_virtual_dev("/product/app", &maj, &min);
    assert(maj == 253u && min == 2u);
    pc_proc_virtual_dev("/apex/com.android.runtime", &maj, &min);
    assert(maj == 0u && min == 21u);
    pc_proc_virtual_dev("/data/local/tmp", &maj, &min);
    assert(maj == 253u && min == 5u);
    pc_proc_virtual_dev("/dev/binder", &maj, &min);
    assert(maj == 0u && min == 15u);
    pc_proc_virtual_dev("/proc/self/status", &maj, &min);
    assert(maj == 0u && min == 4u);
    pc_proc_virtual_dev("/sys/fs/selinux", &maj, &min);
    assert(maj == 0u && min == 16u);
    pc_proc_virtual_dev("/unknown_root", &maj, &min);
    assert(maj == 253u && min == 0u);
    assert(pc_proc_makedev(253u, 5u) == 0xfd05ull);
    assert(pc_proc_makedev(0u, 4u) == 4ull);

    /* 2. mounts 与 mountinfo 合成一致性 */
    char buf[2048];
    size_t ml = pc_proc_synth_mounts(buf, sizeof(buf));
    assert(ml > 0u);
    assert(strstr(buf, "/dev/block/dm-0 /system erofs ro,relatime 0 0\n") != NULL);
    assert(strstr(buf, "/dev/block/dm-5 /data ext4 rw,relatime 0 0\n") != NULL);
    assert(strstr(buf, "/data/user/0") == NULL);

    size_t il = pc_proc_synth_mountinfo(buf, sizeof(buf));
    assert(il > 0u);
    assert(strstr(buf, " 253:0 / /system ro,relatime - erofs /dev/block/dm-0 ro\n") != NULL);
    assert(strstr(buf, " 253:5 / /data rw,relatime - ext4 /dev/block/dm-5 rw\n") != NULL);
    assert(strstr(buf, " 0:4 / /proc rw,relatime - proc proc rw\n") != NULL);

    /* 3. /proc/net/{unix,arp} 拒绝规则（正例与负例） */
    assert(pc_proc_is_net_restricted("/proc/net/unix") == 1);
    assert(pc_proc_is_net_restricted("/proc/net/arp") == 1);
    assert(pc_proc_is_net_restricted("/proc/self/net/unix") == 1);
    assert(pc_proc_is_net_restricted("/proc/self/net/arp") == 1);
    assert(pc_proc_is_net_restricted("/proc/thread-self/net/unix") == 1);
    assert(pc_proc_is_net_restricted("/proc/123/net/arp") == 1);
    assert(pc_proc_is_net_restricted("/proc/self/net/tcp") == 0);
    assert(pc_proc_is_net_restricted("/proc/123/status") == 0);
    assert(pc_proc_is_net_restricted("/proc/abc/net/unix") == 0);

    assert(pc_proc_is_synth_global("/proc/mounts") == 1);
    assert(pc_proc_is_synth_global("/proc/cmdline") == 1);
    assert(pc_proc_is_synth_global("/proc/version") == 1);
    assert(pc_proc_is_synth_global("/proc/meminfo") == 0);

    /* 4. maps 通用净化（剥离 host_root、隐匿引擎/宿主、保留 Zygisk 示例直到回调拦截） */
    const char *host_root = "/data/user/0/io.github.shtouq.phantomcore/files/guest/rootfs";
    const char *host_run = "/data/user/0/io.github.shtouq.phantomcore/files/run";
    const char *raw_maps =
        "1000-2000 r-xp 00000000 fd:00 10 /data/user/0/io.github.shtouq.phantomcore/files/guest/rootfs/system/bin/sh\n"
        "2000-3000 r-xp 00000000 fd:00 11 /data/app/~~abc/io.github.shtouq.phantomcore-xyz/lib/arm64/libphantom_ulx.so\n"
        "3000-4000 r-xp 00000000 fd:00 12 /data/app/~~abc/io.github.shtouq.phantomcore-xyz/lib/arm64/libgfxstream_backend.so\n"
        "4000-5000 r-xp 00000000 fd:00 13 /data/user/0/io.github.shtouq.phantomcore/files/guest/rootfs/data/local/tmp/libpc_zygisk_sample.so\n"
        "4500-4800 r--p 00000000 fd:2c 20 /data/data/io.github.shtouq.phantomcore/files/guest/rootfs/system/lib64/libc++.so\n"
        "5000-6000 rw-p 00000000 00:00 14 /memfd:pc (deleted)\n"
        "6000-7000 rw-p 00000000 fd:05 15 /data/user/0/io.github.shtouq.phantomcore/files/run/ctl.sock\n"
        "7000-8000 r--p 00000000 fd:00 16 [vdso]\n";
    char mout[2048];
    size_t ol = pc_proc_sanitize_maps(raw_maps, strlen(raw_maps), host_root, host_run, NULL, mout, sizeof(mout));
    assert(ol > 0u);
    assert(strstr(mout, " /system/bin/sh\n") != NULL);
    assert(strstr(mout, " /system/lib64/libc++.so\n") != NULL);
    assert(strstr(mout, " /data/local/tmp/libpc_zygisk_sample.so\n") != NULL);
    assert(strstr(mout, "[vdso]\n") != NULL);
    assert(strstr(mout, "libphantom_") == NULL);
    assert(strstr(mout, "libgfxstream_backend") == NULL);
    assert(strstr(mout, "io.github.shtouq.phantomcore") == NULL);
    assert(strstr(mout, "/data/app/") == NULL);
    assert(strstr(mout, "/data/user/0/") == NULL);
    assert(strstr(mout, "/memfd:pc") == NULL);
    assert(strstr(mout, "ctl.sock") == NULL);

    /* 开启 extra_hide 回调（模拟 OverlayFS denylist）后，示例模块亦被隐藏 */
    (void)pc_proc_sanitize_maps(raw_maps, strlen(raw_maps), host_root, host_run, mock_hide_zygisk, mout, sizeof(mout));
    assert(strstr(mout, "libpc_zygisk_sample.so") == NULL);
    assert(strstr(mout, " /system/bin/sh\n") != NULL);

    /* 5. cmdline / version / uname 净化 */
    const char *raw_cmd =
        "console=ttyAMA0 androidboot.hardware=ranchu androidboot.qemu=1 "
        "androidboot.verifiedbootstate=orange androidboot.vbmeta.device_state=unlocked "
        "androidboot.serialno=clean01\n";
    char cout[512];
    (void)pc_proc_sanitize_cmdline(raw_cmd, strlen(raw_cmd), cout, sizeof(cout));
    assert(strstr(cout, "ranchu") == NULL);
    assert(strstr(cout, "qemu") == NULL);
    assert(strstr(cout, "orange") == NULL);
    assert(strstr(cout, "unlocked") == NULL);
    assert(strstr(cout, "console=ttyAMA0") != NULL);
    assert(strstr(cout, "androidboot.verifiedbootstate=green") != NULL);
    assert(strstr(cout, "androidboot.vbmeta.device_state=locked") != NULL);

    char vout[512];
    const char *tainted_ver = "Linux version 5.4.281-qemu-test-keys (builder@host) #1 SMP PREEMPT\n";
    (void)pc_proc_sanitize_version(tainted_ver, strlen(tainted_ver), "5.4.281-qgki-abc", "#1 SMP PREEMPT", vout, sizeof(vout));
    assert(strstr(vout, "qemu") == NULL);
    assert(strstr(vout, "test-keys") == NULL);
    assert(strstr(vout, "Linux version 5.4.281-qgki-abc") != NULL);

    (void)pc_proc_sanitize_version("", 0u, "5.4.281-qgki-abc", "#1 SMP PREEMPT", vout, sizeof(vout));
    assert(strstr(vout, "Linux version 5.4.281-qgki-abc") != NULL);

    char sysn[65] = "Linux", node[65] = "qemu-host", rel[65] = "5.4.281-qgki-virtio-eng.1",
         ver[65] = "#1 SMP test-keys", mach[65] = "aarch64";
    pc_proc_sanitize_utsname(sysn, node, rel, ver, mach, 65u);
    assert(strcmp(sysn, "Linux") == 0);
    assert(strcmp(node, "localhost") == 0);
    assert(strcmp(rel, "5.4.281-qgki") == 0);
    assert(strcmp(ver, "#1 SMP PREEMPT") == 0);
    assert(strcmp(mach, "aarch64") == 0);

    printf("proc_sanitize_test: ALL PASS\n");
    return 0;
}
