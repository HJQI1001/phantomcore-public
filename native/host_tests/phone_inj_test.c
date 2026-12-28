/* PhantomCore M3-2c: PhoneInjection resources.arsc / AXML / 路径白名单宿主机单测。 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "pc/pc_phone_inj.h"

static int g_pass = 0;
static int g_fail = 0;

static void check_cond(int ok, const char *name) {
    if (ok) {
        g_pass++;
        printf("phone_inj_test: PASS %s\n", name);
    } else {
        g_fail++;
        printf("phone_inj_test: FAIL %s\n", name);
    }
}

static void put_u16(uint8_t *p, uint16_t v) {
    p[0] = (uint8_t)(v & 0xFFu);
    p[1] = (uint8_t)((v >> 8) & 0xFFu);
}

static void put_u32(uint8_t *p, uint32_t v) {
    p[0] = (uint8_t)(v & 0xFFu);
    p[1] = (uint8_t)((v >> 8) & 0xFFu);
    p[2] = (uint8_t)((v >> 16) & 0xFFu);
    p[3] = (uint8_t)((v >> 24) & 0xFFu);
}

/* 构造最小合法 resources.arsc：ResTable + StringPool(1 字符串) + ResTable_package(288B) */
static size_t build_valid_arsc(uint8_t *out, uint32_t pkg_cnt_hdr, int include_pkg_chunk) {
    const uint32_t pool_hdr = 28u;
    const uint32_t idx_size = 4u;
    const uint32_t str_data = 4u; /* len8(1) + len8(1) + 'a' + '\0' */
    const uint32_t pool_size = pool_hdr + idx_size + str_data;
    const uint32_t pkg_hdr = 288u;
    const uint32_t total = 12u + pool_size + (include_pkg_chunk ? pkg_hdr : 0u);
    memset(out, 0, total);
    put_u16(out + 0u, PC_RES_TABLE_TYPE);
    put_u16(out + 2u, 12u);
    put_u32(out + 4u, total);
    put_u32(out + 8u, pkg_cnt_hdr);

    uint8_t *pool = out + 12u;
    put_u16(pool + 0u, PC_RES_STRING_POOL_TYPE);
    put_u16(pool + 2u, (uint16_t)pool_hdr);
    put_u32(pool + 4u, pool_size);
    put_u32(pool + 8u, 1u);
    put_u32(pool + 12u, 0u);
    put_u32(pool + 16u, PC_RES_STRING_POOL_UTF8);
    put_u32(pool + 20u, pool_hdr + idx_size);
    put_u32(pool + 24u, 0u);
    put_u32(pool + pool_hdr, 0u);
    pool[pool_hdr + idx_size + 0u] = 1u;
    pool[pool_hdr + idx_size + 1u] = 1u;
    pool[pool_hdr + idx_size + 2u] = 'a';
    pool[pool_hdr + idx_size + 3u] = 0u;

    if (include_pkg_chunk) {
        uint8_t *pkg = out + 12u + pool_size;
        put_u16(pkg + 0u, PC_RES_TABLE_PACKAGE_TYPE);
        put_u16(pkg + 2u, (uint16_t)pkg_hdr);
        put_u32(pkg + 4u, pkg_hdr);
        put_u32(pkg + 8u, 0x7Fu);
    }
    return total;
}

/* 构造最小合法二进制 AXML（UTF-8 或 UTF-16LE） */
static size_t build_axml_single(uint8_t *out, const char *s, int utf8) {
    size_t slen = strlen(s);
    const uint32_t pool_hdr = 28u;
    const uint32_t idx_size = 4u;
    uint32_t str_bytes = utf8 ? (uint32_t)(2u + slen + 1u) : (uint32_t)(2u + (slen + 1u) * 2u);
    uint32_t pad = (4u - (str_bytes % 4u)) % 4u;
    uint32_t pool_size = pool_hdr + idx_size + str_bytes + pad;
    uint32_t total = 8u + pool_size;
    memset(out, 0, total);
    put_u16(out + 0u, PC_RES_XML_TYPE);
    put_u16(out + 2u, 8u);
    put_u32(out + 4u, total);

    uint8_t *pool = out + 8u;
    put_u16(pool + 0u, PC_RES_STRING_POOL_TYPE);
    put_u16(pool + 2u, (uint16_t)pool_hdr);
    put_u32(pool + 4u, pool_size);
    put_u32(pool + 8u, 1u);
    put_u32(pool + 12u, 0u);
    put_u32(pool + 16u, utf8 ? PC_RES_STRING_POOL_UTF8 : 0u);
    put_u32(pool + 20u, pool_hdr + idx_size);
    put_u32(pool + 24u, 0u);
    put_u32(pool + pool_hdr, 0u);

    uint8_t *sd = pool + pool_hdr + idx_size;
    if (utf8) {
        sd[0] = (uint8_t)slen;
        sd[1] = (uint8_t)slen;
        memcpy(sd + 2u, s, slen);
        sd[2u + slen] = 0u;
    } else {
        put_u16(sd, (uint16_t)slen);
        for (size_t i = 0u; i < slen; i++) {
            put_u16(sd + 2u + i * 2u, (uint16_t)(unsigned char)s[i]);
        }
    }
    return total;
}

int main(void) {
    uint8_t buf[1024];

    /* resources.arsc 正例与负例 */
    size_t arsc_len = build_valid_arsc(buf, 1u, 1);
    check_cond(pc_arsc_validate(buf, arsc_len) == 0, "arsc_valid");
    check_cond(pc_arsc_validate(buf, arsc_len - 1u) == -1, "arsc_reject_truncated");
    check_cond(pc_arsc_validate(buf, 8u) == -1, "arsc_reject_short");

    build_valid_arsc(buf, 1u, 1);
    put_u16(buf, 0x9999u);
    check_cond(pc_arsc_validate(buf, arsc_len) == -1, "arsc_reject_bad_magic");

    build_valid_arsc(buf, 1u, 1);
    put_u32(buf + 4u, (uint32_t)(arsc_len + 16u));
    check_cond(pc_arsc_validate(buf, arsc_len) == -1, "arsc_reject_size_mismatch");

    /* 字符串计数炸弹 */
    build_valid_arsc(buf, 1u, 1);
    put_u32(buf + 12u + 8u, 500000u);
    check_cond(pc_arsc_validate(buf, arsc_len) == -1, "arsc_reject_string_bomb");

    /* 样式计数炸弹 */
    build_valid_arsc(buf, 1u, 1);
    put_u32(buf + 12u + 12u, 100000u);
    check_cond(pc_arsc_validate(buf, arsc_len) == -1, "arsc_reject_style_bomb");

    /* 声明包计数与实际 chunk 不一致 / 超过上限 */
    size_t no_pkg_len = build_valid_arsc(buf, 1u, 0);
    check_cond(pc_arsc_validate(buf, no_pkg_len) == -1, "arsc_reject_missing_pkg");
    build_valid_arsc(buf, 65u, 1);
    check_cond(pc_arsc_validate(buf, arsc_len) == -1, "arsc_reject_pkg_overflow");

    /* 字符串偏移越界（pool stringsStart 超过 chunk） */
    build_valid_arsc(buf, 1u, 1);
    put_u32(buf + 12u + 20u, 999u);
    check_cond(pc_arsc_validate(buf, arsc_len) == -1, "arsc_reject_bad_str_start");

    /* 截断的 ResTable_package header */
    build_valid_arsc(buf, 1u, 1);
    put_u16(buf + 12u + 36u + 2u, 128u);
    check_cond(pc_arsc_validate(buf, arsc_len) == -1, "arsc_reject_short_pkg_hdr");

    /* 二进制 AXML（UTF-8 / UTF-16LE）正负例 */
    const char *tok = "android.uid.phone";
    size_t axml_len = build_axml_single(buf, tok, 1);
    check_cond(pc_axml_has_token(buf, axml_len, tok) == 1, "axml_utf8_match");

    axml_len = build_axml_single(buf, "android.uid.system", 1);
    check_cond(pc_axml_has_token(buf, axml_len, tok) == 0, "axml_utf8_nomatch");

    axml_len = build_axml_single(buf, "android.uid.phone.extra", 1);
    check_cond(pc_axml_has_token(buf, axml_len, tok) == 0, "axml_utf8_exact_only");

    axml_len = build_axml_single(buf, tok, 0);
    check_cond(pc_axml_has_token(buf, axml_len, tok) == 1, "axml_utf16_match");

    axml_len = build_axml_single(buf, "com.example.benign", 0);
    check_cond(pc_axml_has_token(buf, axml_len, tok) == 0, "axml_utf16_nomatch");

    /* 越界字符串表偏移 */
    axml_len = build_axml_single(buf, tok, 1);
    put_u32(buf + 8u + 28u, 500u);
    check_cond(pc_axml_has_token(buf, axml_len, tok) == -1, "axml_reject_oob_offset");

    /* 截断长度编码 */
    axml_len = build_axml_single(buf, tok, 1);
    buf[8u + 32u + 1u] = 99u;
    check_cond(pc_axml_has_token(buf, axml_len, tok) == -1, "axml_reject_trunc_str");

    /* 明文 XML 正负例与 NUL 拒收 */
    const char *xml_hit = "<manifest android:sharedUserId=\"android.uid.phone\"/>";
    check_cond(pc_axml_has_token((const uint8_t *)xml_hit, strlen(xml_hit), tok) == 1, "xml_plain_match");
    const char *xml_miss = "<manifest android:sharedUserId=\"android.uid.phone2\"/>";
    check_cond(pc_axml_has_token((const uint8_t *)xml_miss, strlen(xml_miss), tok) == 0, "xml_plain_nomatch");
    const uint8_t xml_nul[] = {'<', 'm', 0, '>'};
    check_cond(pc_axml_has_token(xml_nul, sizeof(xml_nul), tok) == -1, "xml_reject_nul");

    /* 目标路径白名单正负例 */
    check_cond(pc_phoneinj_guest_target_ok("/system/priv-app/SampleInj/SampleInj.apk") == 1, "path_system_ok");
    check_cond(pc_phoneinj_guest_target_ok("/system_ext/app/A/A.apk") == 1, "path_system_ext_ok");
    check_cond(pc_phoneinj_guest_target_ok("/product/priv-app/B/B.apk") == 1, "path_product_ok");
    check_cond(pc_phoneinj_guest_target_ok("/vendor/app/C/C.apk") == 1, "path_vendor_ok");
    check_cond(pc_phoneinj_guest_target_ok("/odm/app/D/D.apk") == 1, "path_odm_ok");
    check_cond(pc_phoneinj_guest_target_ok("/data/app/X/X.apk") == 0, "path_reject_data");
    check_cond(pc_phoneinj_guest_target_ok("/proc/self/cmdline") == 0, "path_reject_proc");
    check_cond(pc_phoneinj_guest_target_ok("/system/../data/X.apk") == 0, "path_reject_traversal");
    check_cond(pc_phoneinj_guest_target_ok("/system/priv-app/") == 0, "path_reject_trailing_slash");
    check_cond(pc_phoneinj_guest_target_ok("system/priv-app/A.apk") == 0, "path_reject_relative");

    printf("phone_inj_test: summary pass=%d fail=%d result=%s\n",
           g_pass, g_fail, g_fail == 0 ? "PASS" : "FAIL");
    return g_fail == 0 ? 0 : 1;
}
