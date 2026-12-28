/* PhantomCore M5-0b: 宿主机 C17 单元测试 —— SO_PEERCRED、NETLINK_ROUTE 与禁绑端口（AC-502） */
#include <assert.h>
#include <stdio.h>
#include <string.h>
#include "pc/pc_net_filter.h"

static size_t append_link_msg(uint8_t *dst, size_t off, uint16_t type, uint32_t pid, const char *ifname) {
    size_t nlen = strlen(ifname) + 1u;
    size_t rta_len = sizeof(pc_rtattr_t) + nlen;
    size_t rta_pad = (rta_len + 3u) & ~(size_t)3u;
    size_t msg_len = sizeof(pc_nlmsghdr_t) + sizeof(pc_ifinfomsg_t) + rta_pad;

    pc_nlmsghdr_t nh;
    memset(&nh, 0, sizeof(nh));
    nh.nlmsg_len = (uint32_t)msg_len;
    nh.nlmsg_type = type;
    nh.nlmsg_seq = 7u;
    nh.nlmsg_pid = pid;
    memcpy(dst + off, &nh, sizeof(nh));

    pc_ifinfomsg_t ifi;
    memset(&ifi, 0, sizeof(ifi));
    ifi.ifi_family = 0u;
    ifi.ifi_index = 1;
    memcpy(dst + off + sizeof(nh), &ifi, sizeof(ifi));

    pc_rtattr_t ra;
    ra.rta_len = (uint16_t)rta_len;
    ra.rta_type = (uint16_t)PC_IFLA_IFNAME;
    memcpy(dst + off + sizeof(nh) + sizeof(ifi), &ra, sizeof(ra));
    memcpy(dst + off + sizeof(nh) + sizeof(ifi) + sizeof(ra), ifname, nlen);
    for (size_t i = rta_len; i < rta_pad; i++) {
        dst[off + sizeof(nh) + sizeof(ifi) + i] = 0u;
    }
    return off + msg_len;
}

static size_t append_done_msg(uint8_t *dst, size_t off, uint32_t pid) {
    pc_nlmsghdr_t nh;
    memset(&nh, 0, sizeof(nh));
    nh.nlmsg_len = sizeof(pc_nlmsghdr_t);
    nh.nlmsg_type = 3u; /* NLMSG_DONE */
    nh.nlmsg_pid = pid;
    memcpy(dst + off, &nh, sizeof(nh));
    return off + sizeof(pc_nlmsghdr_t);
}

static int count_ifname(const uint8_t *buf, size_t len, const char *want) {
    int hits = 0;
    size_t off = 0u;
    while (off + sizeof(pc_nlmsghdr_t) <= len) {
        pc_nlmsghdr_t nh;
        memcpy(&nh, buf + off, sizeof(nh));
        if (nh.nlmsg_type == PC_RTM_NEWLINK && nh.nlmsg_len >= 36u) {
            const char *name = (const char *)(buf + off + 36u);
            if (strcmp(name, want) == 0) hits++;
        }
        off += ((size_t)nh.nlmsg_len + 3u) & ~(size_t)3u;
    }
    return hits;
}

int main(void) {
    /* 1. 自然对齐 ABI 校验 */
    assert(sizeof(pc_netlink_policy_t) == 16u);
    assert(sizeof(pc_nlmsghdr_t) == 16u);
    assert(sizeof(pc_ifinfomsg_t) == 16u);
    assert(sizeof(pc_rtattr_t) == 4u);

    pc_netlink_policy_t pol = pc_net_default_policy();

    /* 2. 禁绑端口 5037/5555（IPv4/IPv6 拒绝，普通端口与 AF_UNIX 放行） */
    uint8_t sa4[16]; memset(sa4, 0, sizeof(sa4));
    uint16_t fam4 = PC_AF_INET; memcpy(sa4, &fam4, 2u);
    sa4[2] = (5037u >> 8) & 0xffu; sa4[3] = 5037u & 0xffu;
    assert(pc_net_is_blocked_bind_addr(sa4, sizeof(sa4), &pol) == 1);
    sa4[2] = (5555u >> 8) & 0xffu; sa4[3] = 5555u & 0xffu;
    assert(pc_net_is_blocked_bind_addr(sa4, sizeof(sa4), &pol) == 1);
    sa4[2] = (8080u >> 8) & 0xffu; sa4[3] = 8080u & 0xffu;
    assert(pc_net_is_blocked_bind_addr(sa4, sizeof(sa4), &pol) == 0);

    uint8_t sa6[28]; memset(sa6, 0, sizeof(sa6));
    uint16_t fam6 = PC_AF_INET6; memcpy(sa6, &fam6, 2u);
    sa6[2] = (5037u >> 8) & 0xffu; sa6[3] = 5037u & 0xffu;
    assert(pc_net_is_blocked_bind_addr(sa6, sizeof(sa6), &pol) == 1);
    sa6[2] = (5555u >> 8) & 0xffu; sa6[3] = 5555u & 0xffu;
    assert(pc_net_is_blocked_bind_addr(sa6, sizeof(sa6), &pol) == 1);
    sa6[2] = (0u >> 8) & 0xffu; sa6[3] = 0u;
    assert(pc_net_is_blocked_bind_addr(sa6, sizeof(sa6), &pol) == 0);

    uint8_t sau[16]; memset(sau, 0, sizeof(sau));
    uint16_t famu = 1u; memcpy(sau, &famu, 2u);
    sau[2] = (5037u >> 8) & 0xffu; sau[3] = 5037u & 0xffu;
    assert(pc_net_is_blocked_bind_addr(sau, sizeof(sau), &pol) == 0);

    /* 3. SO_PEERCRED 翻译（表内虚拟凭据 / 表外 nobody 且不泄露宿主 PID） */
    int32_t opid = -1; uint32_t ouid = 0u, ogid = 0u;
    pc_net_translate_ucred(1, 17, 10001u, 10001u, &opid, &ouid, &ogid);
    assert(opid == 17 && ouid == 10001u && ogid == 10001u);
    pc_net_translate_ucred(0, 99999, 10289u, 10289u, &opid, &ouid, &ogid);
    assert(opid == 0 && ouid == 65534u && ogid == 65534u);

    /* 4. q5-1 = A：保留 tun0/ppp0/lo/wlan0，仅剥离内部虚拟化残留并重写 nlmsg_pid */
    uint8_t buf[1024];
    memset(buf, 0, sizeof(buf));
    size_t len = 0u;
    len = append_link_msg(buf, len, PC_RTM_NEWLINK, 25000u, "lo");
    len = append_link_msg(buf, len, PC_RTM_NEWLINK, 25000u, "tun0");
    len = append_link_msg(buf, len, PC_RTM_NEWLINK, 25000u, "ppp0");
    len = append_link_msg(buf, len, PC_RTM_NEWLINK, 25000u, "wlan0");
    len = append_link_msg(buf, len, PC_RTM_NEWLINK, 25000u, "pc_virt0");
    len = append_link_msg(buf, len, PC_RTM_NEWLINK, 25000u, "phantom0");
    len = append_link_msg(buf, len, PC_RTM_NEWLINK, 25000u, "gvisor0");
    len = append_done_msg(buf, len, 25000u);

    size_t out_len = 0u;
    uint32_t dropped = 0u;
    assert(pc_netlink_filter_route_buf(buf, len, &pol, 25000, 12, &out_len, &dropped) == 0);
    assert(dropped == 3u);
    assert(out_len < len);
    assert(count_ifname(buf, out_len, "lo") == 1);
    assert(count_ifname(buf, out_len, "tun0") == 1);
    assert(count_ifname(buf, out_len, "ppp0") == 1);
    assert(count_ifname(buf, out_len, "wlan0") == 1);
    assert(count_ifname(buf, out_len, "pc_virt0") == 0);
    assert(count_ifname(buf, out_len, "phantom0") == 0);
    assert(count_ifname(buf, out_len, "gvisor0") == 0);

    pc_nlmsghdr_t first;
    memcpy(&first, buf, sizeof(first));
    assert(first.nlmsg_pid == 12u);

    /* 5. 畸形 / 截断 / 溢出负例全拒（-1） */
    uint8_t bad[64];
    memset(bad, 0, sizeof(bad));
    assert(pc_netlink_filter_route_buf(bad, 8u, &pol, 25000, 12, &out_len, &dropped) == -1);
    pc_nlmsghdr_t bnh = { 8u, PC_RTM_NEWLINK, 0u, 0u, 0u };
    memcpy(bad, &bnh, sizeof(bnh));
    assert(pc_netlink_filter_route_buf(bad, 16u, &pol, 25000, 12, &out_len, &dropped) == -1);
    bnh.nlmsg_len = 128u;
    memcpy(bad, &bnh, sizeof(bnh));
    assert(pc_netlink_filter_route_buf(bad, 32u, &pol, 25000, 12, &out_len, &dropped) == -1);
    bnh.nlmsg_len = 24u; /* RTM_NEWLINK 缺少完整 ifinfomsg */
    memcpy(bad, &bnh, sizeof(bnh));
    assert(pc_netlink_filter_route_buf(bad, 24u, &pol, 25000, 12, &out_len, &dropped) == -1);
    bnh.nlmsg_len = 36u;
    memcpy(bad, &bnh, sizeof(bnh));
    pc_rtattr_t bra = { 2u, PC_IFLA_IFNAME }; /* rta_len < 4 */
    memcpy(bad + 32u, &bra, sizeof(bra));
    assert(pc_netlink_filter_route_buf(bad, 36u, &pol, 25000, 12, &out_len, &dropped) == -1);
    bra.rta_len = 40u; /* rta_len > a_rem */
    memcpy(bad + 32u, &bra, sizeof(bra));
    assert(pc_netlink_filter_route_buf(bad, 36u, &pol, 25000, 12, &out_len, &dropped) == -1);

    pc_netlink_policy_t tiny = pol;
    tiny.max_msg_bytes = 16u;
    assert(pc_netlink_filter_route_buf(bad, 36u, &tiny, 25000, 12, &out_len, &dropped) == -1);

    printf("net_cred_test: ALL PASS\n");
    return 0;
}
