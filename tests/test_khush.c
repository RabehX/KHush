/* SPDX-License-Identifier: GPL-3.0-or-later */
#define _GNU_SOURCE
#include <assert.h>
#include <pthread.h>
#include <sched.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "../core/core.h"
#include "../core/kruntime.h"
#include "../core/parcel.h"
#include "../core/path.h"
#include "../core/uapi.h"

static uint8_t  g_kbuf[8192];
static uint32_t g_kbuf_size;

static int g_fail_ctu_after = -1;

unsigned long khush_os_lock(khush_lock_t *l)
{
    while (__atomic_exchange_n(&l->raw, 1ULL, __ATOMIC_ACQUIRE) != 0ULL) sched_yield();
    return 0;
}
void khush_os_unlock(khush_lock_t *l, unsigned long f)
{
    (void)f;
    __atomic_store_n(&l->raw, 0ULL, __ATOMIC_RELEASE);
}
void khush_os_relax(void)
{
    sched_yield();
}
int khush_os_copy_from_user(void *dst, const void *uaddr, size_t n)
{
    if (!dst || !uaddr || n == 0) return -1;
    memcpy(dst, uaddr, n);
    return 0;
}
int khush_os_copy_to_user(void *uaddr, const void *src, size_t n)
{
    if (!uaddr || !src || n == 0) return -1;
    if (g_fail_ctu_after >= 0) {
        if (g_fail_ctu_after == 0) return -1;
        g_fail_ctu_after--;
    }
    memcpy(uaddr, src, n);
    return 0;
}
int khush_os_write_ro_user(void *uaddr, const void *orig, const void *patch, size_t n)
{
    if (!uaddr || !orig || !patch || n == 0) return -1;
    if (memcmp(uaddr, orig, n) != 0) return -1;
    memcpy(uaddr, patch, n);
    return 0;
}
int khush_os_binder_copy_to(void *alloc, void *buffer, uint64_t off, const void *src, size_t n)
{
    (void)alloc;
    if (!buffer || !src || n == 0 || off + n > sizeof(g_kbuf)) return -1;
    memcpy((uint8_t *)buffer + off, src, n);
    return 0;
}
const char *khush_os_backend_name(void) { return "test"; }

struct parcel_writer {
    uint8_t  buf[4096];
    uint32_t pos;
};

static void pw_init(struct parcel_writer *w) { memset(w, 0, sizeof(*w)); }

static void pw_u32(struct parcel_writer *w, uint32_t v)
{
    w->buf[w->pos++] = (uint8_t)(v & 0xFF);
    w->buf[w->pos++] = (uint8_t)((v >> 8) & 0xFF);
    w->buf[w->pos++] = (uint8_t)((v >> 16) & 0xFF);
    w->buf[w->pos++] = (uint8_t)((v >> 24) & 0xFF);
}

static void pw_str16(struct parcel_writer *w, const char *s)
{
    if (!s) { pw_u32(w, 0xFFFFFFFFU); return; }
    uint32_t len = (uint32_t)strlen(s);
    pw_u32(w, len);
    for (uint32_t i = 0; i < len; i++) {
        w->buf[w->pos++] = (uint8_t)s[i];
        w->buf[w->pos++] = 0;
    }
    w->buf[w->pos++] = 0;
    w->buf[w->pos++] = 0;
    while (w->pos & 3U) w->buf[w->pos++] = 0;
}

static void pw_str8(struct parcel_writer *w, const char *s)
{
    if (!s) { pw_u32(w, 0xFFFFFFFFU); return; }
    uint32_t len = (uint32_t)strlen(s);
    pw_u32(w, len);
    for (uint32_t i = 0; i < len; i++) w->buf[w->pos++] = (uint8_t)s[i];
    w->buf[w->pos++] = 0;
    while (w->pos & 3U) w->buf[w->pos++] = 0;
}

static void pw_iface_a11(struct parcel_writer *w, const char *desc)
{
    pw_u32(w, 0);
    pw_u32(w, 0xFFFFFFFFU);
    pw_u32(w, KHUSH_PARCEL_SYST_HEADER);
    pw_str16(w, desc);
}

static void pw_iface_a10(struct parcel_writer *w, const char *desc)
{
    pw_u32(w, 0);
    pw_u32(w, 0xFFFFFFFFU);
    pw_str16(w, desc);
}

static void pw_resolveinfo(struct parcel_writer *w, const char *cls, const char *pkg,
                           int use_u16, uint32_t bundle_len)
{
    pw_u32(w, 1U);
    pw_u32(w, 1U);
    if (use_u16) {
        pw_str16(w, cls);
        pw_str16(w, pkg);
    } else {
        pw_str8(w, cls);
        pw_str8(w, pkg);
    }
    pw_u32(w, 0); pw_u32(w, 0); pw_u32(w, 0); pw_u32(w, 0);
    pw_u32(w, bundle_len);
    pw_u32(w, 0);
    pw_u32(w, (uint32_t)-10000);
}

static void deliver_reply(uint32_t uid, uint32_t tid, uint32_t br_cmd,
                          uint8_t *reply_buf, uint32_t reply_len,
                          const uint64_t *offsets, uint64_t offsets_sz)
{
    struct { uint32_t cmd; struct khush_binder_tx_data tr; } __attribute__((packed)) br_pkt;
    memset(&br_pkt, 0, sizeof(br_pkt));
    br_pkt.cmd = br_cmd;
    br_pkt.tr.data_buffer = (uint64_t)(uintptr_t)reply_buf;
    br_pkt.tr.data_size = reply_len;
    br_pkt.tr.data_offsets = (uint64_t)(uintptr_t)offsets;
    br_pkt.tr.offsets_size = offsets_sz;

    struct khush_binder_write_read bwr;
    memset(&bwr, 0, sizeof(bwr));
    bwr.read_buffer = (uint64_t)(uintptr_t)&br_pkt;
    bwr.read_size = sizeof(br_pkt);

    struct khush_ioctl_ctx ctx;
    assert(khush_binder_on_ioctl_enter(uid, tid, &bwr, 0, &ctx) == 1);
    bwr.read_consumed = sizeof(br_pkt);
    khush_binder_on_ioctl_exit(uid, &ctx);
}

static void test_parcel_parsers(void)
{
    struct parcel_writer w;
    uint32_t arg0 = 0;
    struct khush_str_ref ref;

    pw_init(&w);
    pw_iface_a11(&w, "android.content.pm.IPackageManager");
    pw_str16(&w, "com.topjohnwu.magisk");
    assert(khush_parcel_parse_iface(w.buf, w.pos, &arg0) == 0);
    assert(khush_parcel_read_str16(w.buf, w.pos, arg0, &ref) == 0);
    assert(khush_str16_equals_ascii(w.buf, &ref, "com.topjohnwu.magisk", 20) == 1);

    pw_init(&w);
    pw_iface_a10(&w, "android.content.pm.IPackageManager");
    pw_str16(&w, "me.weishu.kernelsu");
    assert(khush_parcel_parse_iface(w.buf, w.pos, &arg0) == 0);
    assert(khush_parcel_read_str16(w.buf, w.pos, arg0, &ref) == 0);
    assert(khush_str16_equals_ascii(w.buf, &ref, "me.weishu.kernelsu", 18) == 1);

    char long_act[700];
    memset(long_act, 'a', sizeof(long_act) - 1);
    long_act[sizeof(long_act) - 1] = '\0';

    pw_init(&w);
    pw_iface_a11(&w, "android.content.pm.IPackageManager");
    pw_u32(&w, 1);
    pw_str8(&w, long_act);
    pw_u32(&w, 3);
    pw_str8(&w, "package");
    pw_u32(&w, 1); pw_str8(&w, "auth");
    pw_u32(&w, 1); pw_str8(&w, "/path");
    pw_u32(&w, 1); pw_str8(&w, "q=1");
    pw_u32(&w, 1); pw_str8(&w, "frag");
    pw_str8(&w, NULL);
    pw_str8(&w, NULL);
    pw_u32(&w, 0);
    pw_u32(&w, 0);
    pw_str8(&w, "com.topjohnwu.magisk");
    pw_str16(&w, "com.topjohnwu.magisk");
    pw_str16(&w, ".Main");
    pw_u32(&w, 0);
    pw_u32(&w, 1);
    pw_str8(&w, "android.intent.category.LAUNCHER");
    assert(w.pos > 700);
    assert(khush_parcel_parse_iface(w.buf, w.pos, &arg0) == 0);
    struct khush_intent_targets tgt;
    assert(khush_parcel_parse_intent(w.buf, w.pos, arg0, 1, &tgt) == 0);
    assert(tgt.has_pkg && tgt.pkg_str8.data_offset > 512U && tgt.pkg_str8.count == 20);
    assert(tgt.has_comp && strcmp((const char *)tgt.pkg_copy, "com.topjohnwu.magisk") == 0);
    assert(tgt.has_cat_launcher == 1);

    uint8_t tiny[8] = {0};
    assert(khush_parcel_parse_iface(tiny, sizeof(tiny), &arg0) == -1);
    printf("[PASS] parcel_parsers\n");
}

static void test_uapi_and_paths(void)
{
    assert(KHUSH_IOC_TYPE(KHUSH_BINDER_WRITE_READ) == 'b');
    assert(KHUSH_IOC_SIZE(KHUSH_BINDER_WRITE_READ) == 48);
    assert(KHUSH_IOC_SIZE(KHUSH_BINDER_WRITE_READ32) == 24);
    assert(KHUSH_IOC_TYPE(KHUSH_BR_REPLY32) == 'r');
    assert(KHUSH_IOC_SIZE(KHUSH_BR_REPLY32) == 40);

    khush_policy_init();
    assert(khush_policy_hide_add(10300, "com.topjohnwu.magisk") == 0);
    assert(khush_policy_hidepath_add("/sdcard/MT2") == 0);
    assert(khush_policy_hidepath_add("/data/local/tmp/secret") == 0);

    assert(khush_match_resolved_path("/data/data/com.topjohnwu.magisk") == 1);
    assert(khush_match_resolved_path("/data/user/10/com.topjohnwu.magisk/files") == 1);
    assert(khush_match_resolved_path("/data/app/~~abc==/com.topjohnwu.magisk-9a==/base.apk") == 1);
    assert(khush_match_resolved_path("/storage/self/primary/Android/data/com.topjohnwu.magisk/files") == 1);
    assert(khush_match_resolved_path("/mnt/runtime/full/emulated/0/MT2/sub") == 1);
    assert(khush_match_resolved_path("/mnt/pass_through/0/emulated/0/MT2") == 1);
    assert(khush_match_resolved_path("/data/misc_ce/0/sdksandbox/com.topjohnwu.magisk") == 1);

    assert(khush_match_resolved_path("/data/data/com.topjohnwu.magisk2") == 0);
    assert(khush_match_resolved_path("/data/data/com.detector.app/cache/com.topjohnwu.magisk") == 0);
    assert(khush_match_resolved_path("/data/data/com.detector.app/cache/MT2") == 0);
    assert(khush_match_resolved_path("/data/data/com.detector.app/cache/secret") == 0);
    assert(khush_match_resolved_path("/sdcard/MT20") == 0);
    assert(khush_match_resolved_path("com.topjohnwu.magisk") == 0);

    assert(khush_match_resolved_path("/sdcard/Android/data\xE2\x80\x8B") == 1);
    assert(khush_match_resolved_path("/sdcard/Android/data/com.topjohnwu.mag\xE2\x80\x8Bisk") == 1);
    assert(khush_match_resolved_path("/sdcard/Android/data/com.benign.app/files/heart\xEF\xB8\x8F.jpg") == 0);
    assert(khush_match_resolved_path("/mnt/user/0/primary/Android/data/com.topjohnwu.magisk") == 1);
    assert(khush_match_resolved_path("/mnt/user/10/primary/MT2/sub") == 1);
    assert(khush_match_resolved_path("/mnt/installer/0/emulated/0/MT2") == 1);
    assert(khush_match_resolved_path("/mnt/androidwritable/0/emulated/0/Android/data/com.topjohnwu.magisk") == 1);

    uint8_t is_sd = 0;
    assert(khush_classify_dir_path("/data/data", &is_sd) == KHUSH_DIR_SCOPE_PKG_PARENT && !is_sd);
    assert(khush_classify_dir_path("/data/user/0", &is_sd) == KHUSH_DIR_SCOPE_PKG_PARENT && !is_sd);
    assert(khush_classify_dir_path("/sdcard", &is_sd) == KHUSH_DIR_SCOPE_SDCARD && is_sd);
    assert(khush_classify_dir_path("/storage/self/primary/Android/data", &is_sd) == KHUSH_DIR_SCOPE_PKG_PARENT && is_sd);
    assert(khush_classify_dir_path("/data/data/com.detector.app/cache", &is_sd) == KHUSH_DIR_SCOPE_NONE);

    printf("[PASS] uapi_and_paths\n");
}

static void test_ctl_ino_filldir_and_dents(void)
{
    khush_policy_init();
    khush_binder_state_init();
    char out[512];

    assert(g_khush.hidden_count == 0 && g_khush.hidden_path_count == 0 && g_khush.hidden_ino_count == 0);
    assert(g_khush.fast_gate == 0U);

    assert(khush_ctl_exec("watch 10200 11", out, sizeof(out)) == 0);
    assert(khush_get_watch_flags(10200) == KHUSH_PROFILE_STANDARD);
    assert(khush_ctl_exec("hide 10300 com.example.root", out, sizeof(out)) == 0);
    assert(khush_ctl_exec("hidepath /sdcard/MT2", out, sizeof(out)) == 0);
    assert(khush_ctl_exec("hidepath /data/local/tmp/local_secret", out, sizeof(out)) == 0);
    assert(khush_ctl_exec("ino 266338402 631958", out, sizeof(out)) == 0);
    assert(khush_is_hidden_ino(266338402, 631958) == 1);
    assert(khush_is_hidden_ino(266338402, 631959) == 0);

    khush_tid_set_dir_scope(9001, "/data/data", 266338402);
    assert(khush_should_hide_filldir(10200, 9001, 631958, "anything_else", 13) == 1);
    assert(khush_should_hide_filldir(10200, 9001, 111111, "com.example.root", 16) == 1);
    assert(khush_should_hide_filldir(10200, 9001, 222222, "com.benign.app", 14) == 0);
    khush_tid_clear_dir_scope(9001);

    khush_tid_set_dir_scope(9001, "/data/data/com.detector.app/cache", 266338402);
    assert(khush_should_hide_filldir(10200, 9001, 777777, "com.example.root", 16) == 0);
    assert(khush_should_hide_filldir(10200, 9001, 777778, "MT2", 3) == 0);
    assert(khush_should_hide_filldir(10200, 9001, 777779, "local_secret", 12) == 0);
    assert(khush_should_hide_filldir(10200, 9001, 777780, "khush", 5) == 0);
    khush_tid_clear_dir_scope(9001);

    khush_tid_set_dir_scope(9002, "/storage/emulated/0", 500);
    assert(khush_should_hide_filldir(10200, 9002, 888, "MT2", 3) == 1);
    assert(khush_should_hide_filldir(10200, 9002, 889, "local_secret", 12) == 0);
    khush_tid_clear_dir_scope(9002);

    khush_tid_set_dir_scope(9003, "/data/local/tmp", 266338402);
    assert(khush_should_hide_filldir(10200, 9003, 901, "local_secret", 12) == 1);
    assert(khush_should_hide_filldir(10200, 9003, 902, "MT2", 3) == 0);
    khush_tid_clear_dir_scope(9003);

    assert(khush_ctl_exec("status", out, sizeof(out)) == 0);
    assert(strstr(out, "ver=" KHUSH_VERSION " backend=test") != NULL);
    assert(strstr(out, "gate=15") != NULL);
    printf("[PASS] ctl_ino_filldir_and_dents\n");
}

static void test_kbuf_binder_and_reply_filters(void)
{
    khush_policy_init();
    khush_binder_state_init();
    char out[256];

    assert(khush_ctl_exec("watch 10500 11", out, sizeof(out)) == 0);
    assert(khush_ctl_exec("hide 10600 com.secret.tool", out, sizeof(out)) == 0);
    assert(khush_ctl_exec("code 0 1 10", out, sizeof(out)) == 0);
    assert(khush_ctl_exec("code 0 14 16", out, sizeof(out)) == 0);
    assert(khush_ctl_exec("code 0 19 21", out, sizeof(out)) == 0);
    assert(khush_ctl_exec("code 0 20 22", out, sizeof(out)) == 0);
    assert(khush_ctl_exec("code 0 9 23", out, sizeof(out)) == 0);
    assert(khush_ctl_exec("code 1 5 24", out, sizeof(out)) == 0);

    struct parcel_writer w;
    pw_init(&w);
    pw_iface_a11(&w, "android.content.pm.IPackageManager");
    pw_str16(&w, "com.secret.tool");
    uint8_t orig_user[256];
    memcpy(orig_user, w.buf, w.pos);

    struct khush_binder_tx_data tr;
    memset(&tr, 0, sizeof(tr));
    tr.code = 10;
    tr.data_size = w.pos;
    tr.data_buffer = (uint64_t)(uintptr_t)w.buf;

    int dead_target = 0;
    assert(khush_binder_plan_tx(10500, 4242, &tr, &dead_target) == 1);
    assert(dead_target == 0);
    assert(memcmp(w.buf, orig_user, w.pos) == 0);

    memcpy(g_kbuf, w.buf, w.pos);
    g_kbuf_size = w.pos;
    uint32_t split = 32;
    khush_binder_apply_kbuf_patches(4242, (void *)1, g_kbuf, 0, split);
    khush_binder_apply_kbuf_patches(4242, (void *)1, g_kbuf, split, g_kbuf_size - split);
    assert(memcmp(w.buf, orig_user, w.pos) == 0);
    assert(memcmp(g_kbuf, orig_user, g_kbuf_size) != 0);

    struct parcel_writer reply_p;
    pw_init(&reply_p);
    pw_u32(&reply_p, (uint32_t)-3);
    char dummy_pkg[16];
    uint32_t pkg_off = w.pos - 36U;
    for (int i = 0; i < 15; i++) dummy_pkg[i] = (char)g_kbuf[pkg_off + 4 + i * 2];
    dummy_pkg[15] = '\0';
    char exc_msg[128];
    snprintf(exc_msg, sizeof(exc_msg), "Unknown package: %s", dummy_pkg);
    pw_str16(&reply_p, exc_msg);

    deliver_reply(10500, 4242, KHUSH_BR_REPLY, reply_p.buf, reply_p.pos, NULL, 0);
    uint8_t expected_u16[30];
    for (int i = 0; i < 15; i++) {
        expected_u16[i * 2] = (uint8_t)"com.secret.tool"[i];
        expected_u16[i * 2 + 1] = 0;
    }
    assert(memmem(reply_p.buf, reply_p.pos, expected_u16, sizeof(expected_u16)) != NULL);
    assert(g_khush.stats.exc_restored == 1);

    pw_init(&w);
    pw_iface_a11(&w, "android.content.pm.IPackageManager");
    pw_u32(&w, 0x00002200U); pw_u32(&w, 0); pw_u32(&w, 0);
    tr.code = 16; tr.data_size = w.pos; tr.data_buffer = (uint64_t)(uintptr_t)w.buf;
    assert(khush_binder_plan_tx(10500, 4243, &tr, &dead_target) == 1);
    assert(khush_binder_tid_has_patches(4243) == 0);
    khush_binder_clear_kbuf_patches(4243);

    pw_init(&w);
    pw_iface_a11(&w, "android.content.pm.IPackageManager");
    pw_u32(&w, 1); pw_str8(&w, "com.test.ACTION"); pw_u32(&w, 0);
    pw_str8(&w, NULL); pw_str8(&w, NULL); pw_u32(&w, 0); pw_u32(&w, 0);
    pw_str8(&w, NULL); pw_str16(&w, NULL);
    tr.code = 22; tr.data_size = w.pos; tr.data_buffer = (uint64_t)(uintptr_t)w.buf;
    assert(khush_binder_plan_tx(10500, 4244, &tr, &dead_target) == 1);

    pw_init(&reply_p);
    pw_u32(&reply_p, 0);
    pw_resolveinfo(&reply_p, "com.secret.tool.Main", "com.secret.tool", 0, 0xFFFFFFFFU);
    deliver_reply(10500, 4244, KHUSH_BR_REPLY, reply_p.buf, reply_p.pos, NULL, 0);
    assert(khush_read_u32(reply_p.buf, 4) == 0U);
    assert(g_khush.stats.single_nulled == 1);

    pw_init(&w);
    pw_iface_a11(&w, "android.content.pm.IPackageManagerNative");
    pw_u32(&w, 40);
    for (int i = 0; i < 40; i++) pw_u32(&w, (i == 37) ? 10600U : (uint32_t)(10100 + i));
    tr.code = 24; tr.data_size = w.pos; tr.data_buffer = (uint64_t)(uintptr_t)w.buf;
    memcpy(g_kbuf, w.buf, w.pos);
    assert(khush_binder_plan_tx(10500, 4245, &tr, &dead_target) == 1);
    khush_binder_apply_kbuf_patches(4245, (void *)1, g_kbuf, 0, w.pos);
    assert(khush_read_u32(g_kbuf, w.pos - 3U * 4U) == KHUSH_DUMMY_APPID);
    assert(khush_read_u32(w.buf, w.pos - 3U * 4U) == 10600U);

    pw_init(&w);
    pw_iface_a11(&w, "android.content.pm.IPackageManager");
    pw_u32(&w, 1); pw_str8(&w, "android.intent.action.MAIN"); pw_u32(&w, 0);
    pw_str8(&w, NULL); pw_str8(&w, NULL); pw_u32(&w, 0); pw_u32(&w, 0);
    pw_str8(&w, NULL); pw_str16(&w, NULL);
    pw_u32(&w, 0); pw_u32(&w, 1); pw_str8(&w, "android.intent.category.INFO");
    tr.code = 23; tr.data_size = w.pos; tr.data_buffer = (uint64_t)(uintptr_t)w.buf;
    assert(khush_binder_plan_tx(10500, 4246, &tr, &dead_target) == 1);
    assert(khush_ctl_exec("counts 9 2", out, sizeof(out)) == 0);
    pw_init(&reply_p);
    pw_u32(&reply_p, 0); pw_u32(&reply_p, 1); pw_u32(&reply_p, 100);
    pw_str16(&reply_p, "android.content.pm.ResolveInfo");
    pw_resolveinfo(&reply_p, "com.benign.Main", "com.benign", 0, 0xFFFFFFFFU);
    pw_u32(&reply_p, 0);
    uint64_t roff = reply_p.pos;
    struct khush_flat_binder_obj fbo = { .type = 0x73682a85U, .handle = 55 };
    memcpy(reply_p.buf + reply_p.pos, &fbo, sizeof(fbo));
    reply_p.pos += sizeof(fbo);
    pw_u32(&reply_p, 0);
    deliver_reply(10500, 4246, KHUSH_BR_REPLY, reply_p.buf, reply_p.pos, &roff, sizeof(roff));
    assert(khush_read_u32(reply_p.buf, 8) == 100U);

    pw_init(&w);
    pw_iface_a11(&w, "android.content.pm.IPackageManager");
    uint32_t arr_off = w.pos;
    pw_u32(&w, 2);
    pw_str16(&w, "com.secret.tool");
    pw_str16(&w, "android");
    tr.code = 21; tr.data_size = w.pos; tr.data_buffer = (uint64_t)(uintptr_t)w.buf;
    memcpy(g_kbuf, w.buf, w.pos);
    assert(khush_binder_plan_tx(10500, 4247, &tr, &dead_target) == 1);
    khush_binder_apply_kbuf_patches(4247, (void *)1, g_kbuf, 0, w.pos);
    struct khush_str_ref chk_ref;
    uint16_t chk_u16[64];
    assert(khush_u_skip_str16((uint64_t)(uintptr_t)g_kbuf, w.pos, arr_off + 4U, &chk_ref, chk_u16, 64) == 0);
    assert(chk_u16[0] == (uint16_t)'z' && chk_u16[1] == (uint16_t)'.' && chk_u16[2] == (uint16_t)'k');
    assert(w.buf[arr_off + 8U] == (uint8_t)'c');

    pw_init(&reply_p);
    pw_u32(&reply_p, 0);
    pw_u32(&reply_p, 2);
    char dummy_str[32];
    size_t slen = strlen("com.secret.tool");
    for (size_t i = 0; i < slen; i++) {
        dummy_str[i] = (i == 0) ? 'z' : (i == 1) ? '.' : (i == 2) ? 'k' : (char)('0' + (i % 10));
    }
    dummy_str[slen] = '\0';
    pw_str16(&reply_p, dummy_str);
    pw_str16(&reply_p, "android");
    deliver_reply(10500, 4247, KHUSH_BR_REPLY, reply_p.buf, reply_p.pos, NULL, 0);
    assert(khush_u_skip_str16((uint64_t)(uintptr_t)reply_p.buf, reply_p.pos, 8, &chk_ref, chk_u16, 64) == 0);
    assert(chk_ref.count == (uint32_t)slen);
    for (size_t i = 0; i < slen; i++) {
        assert(chk_u16[i] == (uint16_t)(unsigned char)"com.secret.tool"[i]);
    }
    assert(khush_u_skip_str16((uint64_t)(uintptr_t)reply_p.buf, reply_p.pos, chk_ref.next_offset, &chk_ref, chk_u16, 64) == 0);
    assert(chk_ref.count == 7U);

    assert(khush_ctl_exec("hidepath /sdcard/MT2", out, sizeof(out)) == 0);
    assert(khush_get_watch_flags(10500) == KHUSH_PROFILE_STANDARD);
    assert(khush_match_resolved_path("/sdcard/MT2") == 1);
    assert(khush_ctl_exec("tx_begin", out, sizeof(out)) == 0);
    assert(khush_get_watch_flags(10500) == KHUSH_PROFILE_STANDARD);
    assert(khush_match_resolved_path("/sdcard/MT2") == 1);
    assert(khush_ctl_exec("watch 10501 11", out, sizeof(out)) == 0);
    assert(khush_ctl_exec("hide 10601 com.next.hidden", out, sizeof(out)) == 0);
    assert(khush_ctl_exec("hidepath /sdcard/NP", out, sizeof(out)) == 0);
    assert(khush_get_watch_flags(10501) == 0U);
    assert(khush_match_resolved_path("/sdcard/NP") == 0);
    assert(khush_ctl_exec("tx_commit", out, sizeof(out)) == 0);
    assert(khush_get_watch_flags(10500) == 0U);
    assert(khush_get_watch_flags(10501) == KHUSH_PROFILE_STANDARD);
    assert(khush_match_resolved_path("/sdcard/MT2") == 0);
    assert(khush_match_resolved_path("/sdcard/NP") == 1);
    assert(khush_ctl_exec("tx_begin", out, sizeof(out)) == 0);
    assert(khush_ctl_exec("tx_abort", out, sizeof(out)) == 0);
    assert(khush_get_watch_flags(10501) == KHUSH_PROFILE_STANDARD);
    assert(khush_ctl_exec("enable 0", out, sizeof(out)) == 0);
    assert(g_khush.watch_bloom64 == 0ULL && g_khush.fast_gate == 0U);
    assert(khush_get_watch_flags(10501) == 0U);
    assert(khush_ctl_exec("enable 1", out, sizeof(out)) == 0);
    assert(khush_get_watch_flags(10501) == KHUSH_PROFILE_STANDARD);

    pw_init(&w);
    pw_iface_a11(&w, "android.content.pm.IPackageManager");
    pw_u32(&w, 1); pw_str8(&w, "com.test.ACTION13"); pw_u32(&w, 0);
    pw_str8(&w, NULL); pw_str8(&w, NULL); pw_u32(&w, 0); pw_u32(&w, 0);
    pw_str8(&w, NULL); pw_str16(&w, NULL);
    tr.code = 22; tr.data_size = w.pos; tr.data_buffer = (uint64_t)(uintptr_t)w.buf;
    assert(khush_binder_plan_tx(10501, 4248, &tr, &dead_target) == 1);
    pw_init(&reply_p);
    pw_u32(&reply_p, 0);
    pw_resolveinfo(&reply_p, "com.next.hidden.Main", "com.next.hidden", 1, 0xFFFFFFFFU);
    deliver_reply(10501, 4248, KHUSH_BR_REPLY, reply_p.buf, reply_p.pos, NULL, 0);
    assert(khush_read_u32(reply_p.buf, 4) == 0U);

    assert(khush_tid_set_dir_scope(9991, "/proc", 0) == 0);
    assert(!khush_has_active_dir_scopes());
    assert(khush_tid_set_dir_scope(9991, "/data/data", 0) == 1);
    assert(khush_has_active_dir_scopes());
    khush_tid_clear_dir_scope(9991);
    assert(!khush_has_active_dir_scopes());
    khush_binder_clear_kbuf_patches(4242);
    khush_binder_clear_kbuf_patches(4243);
    khush_binder_clear_kbuf_patches(4245);
    khush_binder_clear_kbuf_patches(4247);
    assert(!khush_has_armed_patches());

    printf("[PASS] kbuf_binder_and_reply_filters\n");
}

static void test_multiuser_compat_and_edge_cases(void)
{
    uint32_t maj = 0, min = 0;
    assert(khush_parse_kver_banner("Linux version 6.12.23-android16-5-g1234", &maj, &min) == 0);
    assert(maj == 6U && min == 12U);
    assert(khush_parse_kver_banner("Linux version 5.10.246-android12", &maj, &min) == 0);
    assert(maj == 5U && min == 10U);
    assert(khush_parse_kver_banner("no-version", &maj, &min) == -1);
    uint64_t parsed = 0;
    assert(khush_parse_u64_ws("  42 99", &parsed) != NULL && parsed == 42ULL);
    assert(khush_is_valid_kptr(0xffffffc080000000ULL) == 1);
    assert(khush_is_valid_kptr(0x0000007f00000000ULL) == 0);

    khush_policy_init();
    khush_binder_state_init();
    char out[512];
    assert(khush_ctl_exec("watch 10200 63", out, sizeof(out)) == 0);
    assert(khush_ctl_exec("hide 0 com.uninstalled.hidden", out, sizeof(out)) == 0);
    assert(khush_ctl_exec("hide 10300 com.installed.hidden", out, sizeof(out)) == 0);
    assert(khush_is_hidden_uid(1000000U) == 0);
    assert(khush_is_hidden_uid(1001000U) == 0);
    assert(khush_fast_watch_possible(1001000U) == 0);
    assert(khush_is_hidden_uid(1010300U) == 1);
    assert(khush_should_hide_prio(10200U, KHUSH_PRIO_USER, -56996, KHUSH_PRIO_USER) == 0);
    assert(khush_should_hide_prio(10200U, KHUSH_PRIO_USER, 10200, KHUSH_PRIO_USER) == 0);
    assert(khush_should_hide_prio(10200U, KHUSH_PRIO_USER, 10300, KHUSH_PRIO_USER) == 1);
    assert(khush_should_hide_prio(10200U, KHUSH_PRIO_USER, 1010300, KHUSH_PRIO_USER) == 1);

    assert(khush_tid_set_dir_scope(7701U, "/data/data", 0U) == 1);
    assert(khush_tid_set_dir_scope(7701U, "/data/user/0", 0U) == 1);
    khush_tid_clear_dir_scope(7701U);
    assert(khush_has_active_dir_scopes());
    assert(khush_should_hide_filldir(10200U, 7701U, 0ULL, "com.installed.hidden", 20) == 1);
    khush_tid_clear_dir_scope(7701U);
    assert(!khush_has_active_dir_scopes());

    khush_arm_log_suppress(10200U);
    char p0 = 5;
    static const char tag_pls[] = "ParceledListSlice";
    static const char msg_pls[] = "Failure retrieving array";
    struct { uint32_t base; uint32_t len; } v32[3] = {
        { (uint32_t)(uintptr_t)&p0, 1U },
        { (uint32_t)(uintptr_t)tag_pls, (uint32_t)(sizeof(tag_pls) - 1U) },
        { (uint32_t)(uintptr_t)msg_pls, (uint32_t)(sizeof(msg_pls) - 1U) },
    };
    if ((uintptr_t)tag_pls < 0x100000000ULL) {
        long fake_ret = 0;
        assert(khush_should_suppress_writev_ex(10200U, v32, 3, 1, &fake_ret) == 1);
        assert(fake_ret == (long)(1U + sizeof(tag_pls) - 1U + sizeof(msg_pls) - 1U));
    }

    assert(khush_ctl_exec("code 0 20 30", out, sizeof(out)) == 0);
    assert(khush_ctl_exec("code 0 14 31", out, sizeof(out)) == 0);
    assert(khush_ctl_exec("code 0 21 32", out, sizeof(out)) == 0);
    assert(khush_ctl_exec("code 0 22 33", out, sizeof(out)) == 0);

    struct khush_binder_write_read bwr;
    memset(&bwr, 0, sizeof(bwr));
    uint8_t dummy_rbuf[128];
    bwr.read_buffer = (uint64_t)(uintptr_t)dummy_rbuf;
    bwr.read_size = sizeof(dummy_rbuf);
    struct khush_ioctl_ctx ctx;
    assert(khush_binder_on_ioctl_enter(10200U, 8801U, &bwr, 0, &ctx) == 0);

    struct parcel_writer w;
    pw_init(&w);
    pw_iface_a11(&w, "android.content.pm.IPackageManager");
    pw_u32(&w, 1); pw_str8(&w, "com.test.ACT"); pw_u32(&w, 0);
    pw_str8(&w, NULL); pw_str8(&w, NULL); pw_u32(&w, 0); pw_u32(&w, 0);
    pw_str8(&w, NULL); pw_str16(&w, NULL);
    struct khush_binder_tx_data tr;
    memset(&tr, 0, sizeof(tr));
    tr.code = 30; tr.data_size = w.pos; tr.data_buffer = (uint64_t)(uintptr_t)w.buf;
    int dead_target = 0;
    assert(khush_binder_plan_tx(10200U, 8801U, &tr, &dead_target) == 1);

    deliver_reply(10200U, 8801U, 0x80407202U, dummy_rbuf, 16U, NULL, 0);

    struct parcel_writer reply_p;
    pw_init(&reply_p);
    pw_u32(&reply_p, 0xFFFFFF80U);
    pw_u32(&reply_p, 4U);
    pw_u32(&reply_p, 0x12345678U);
    pw_u32(&reply_p, 0U);
    pw_resolveinfo(&reply_p, "com.installed.hidden.Main", "com.installed.hidden", 0, 0U);
    deliver_reply(10200U, 8801U, KHUSH_BR_REPLY, reply_p.buf, reply_p.pos, NULL, 0);
    assert(khush_read_u32(reply_p.buf, 16) == 0U);

    pw_init(&w);
    pw_iface_a11(&w, "android.content.pm.IPackageManager");
    pw_str16(&w, "android");
    pw_str16(&w, "com.installed.hidden");
    memset(&tr, 0, sizeof(tr));
    tr.code = 32; tr.flags = 0x01U;
    tr.data_size = w.pos; tr.data_buffer = (uint64_t)(uintptr_t)w.buf;
    memcpy(g_kbuf, w.buf, w.pos);
    assert(khush_binder_plan_tx(10200U, 8802U, &tr, &dead_target) == 1);
    uint32_t mid = w.pos - 20U;
    khush_binder_apply_kbuf_patches(8802U, (void *)1, g_kbuf, 0, mid);
    khush_binder_apply_kbuf_patches(8802U, (void *)1, g_kbuf, mid, w.pos - mid);
    assert(!khush_binder_tid_has_patches(8802U));
    assert(memcmp(g_kbuf, w.buf, w.pos) != 0);
    bwr.read_consumed = 0;
    assert(khush_binder_on_ioctl_enter(10200U, 8802U, &bwr, 0, &ctx) == 0);

    pw_init(&w);
    pw_iface_a11(&w, "android.content.pm.IPackageManager");
    pw_u32(&w, 1000U);
    pw_u32(&w, 10300U);
    memset(&tr, 0, sizeof(tr));
    tr.code = 33; tr.data_size = w.pos; tr.data_buffer = (uint64_t)(uintptr_t)w.buf;
    memcpy(g_kbuf, w.buf, w.pos);
    assert(khush_binder_plan_tx(10200U, 8803U, &tr, &dead_target) == 1);
    khush_binder_apply_kbuf_patches(8803U, (void *)1, g_kbuf, 0, w.pos);
    assert(khush_read_u32(g_kbuf, w.pos - 8U) == 1000U);
    assert(khush_read_u32(g_kbuf, w.pos - 4U) == KHUSH_DUMMY_APPID);

    assert(khush_ctl_exec("status", out, sizeof(out)) == 0);
    assert(strstr(out, "intent_hushed=") != NULL);
    assert(strstr(out, "bulk_stripped=") != NULL);
    assert(g_khush.bank_readers[0] == 0 && g_khush.bank_readers[1] == 0);

    printf("[PASS] multiuser_compat_and_edge_cases\n");
}

static void test_visibility_modes_and_gates(void)
{
    khush_policy_init();
    khush_binder_state_init();
    char out[512];

    assert(g_khush.fast_gate == 0U);
    assert(khush_ctl_exec("probe_sync", out, sizeof(out)) == 0 && strcmp(out, "ok") == 0);

    assert(khush_ctl_exec("tx_begin", out, sizeof(out)) == 0);
    assert(khush_ctl_exec("watch 10200 1 com.iso.alpha", out, sizeof(out)) == 0);
    assert(khush_ctl_exec("hide 10300 com.explicit.hidden", out, sizeof(out)) == 0);
    assert(khush_ctl_exec("ino 266338402 800001", out, sizeof(out)) == 0);
    assert(khush_ctl_exec("tx_commit", out, sizeof(out)) == 0);
    assert(g_khush.fast_gate == KHUSH_GATE_BINDER);

    assert(khush_ctl_exec("watch 10200 11 com.iso.alpha", out, sizeof(out)) == 0);
    assert(g_khush.fast_gate == (KHUSH_GATE_BINDER | KHUSH_GATE_VFS_PATH |
                                 KHUSH_GATE_VFS_INO | KHUSH_GATE_VFS_DENTS));

    assert(khush_ctl_exec("watch 10200 63 com.iso.alpha", out, sizeof(out)) == 0);
    assert(g_khush.fast_gate == (KHUSH_GATE_BINDER | KHUSH_GATE_VFS_PATH |
                                 KHUSH_GATE_VFS_INO | KHUSH_GATE_VFS_DENTS |
                                 KHUSH_GATE_VFS_PRIO | KHUSH_GATE_VFS_LOGV));

    assert(khush_ctl_exec("enable 0", out, sizeof(out)) == 0);
    assert(g_khush.fast_gate == 0U);
    assert(khush_ctl_exec("enable 1", out, sizeof(out)) == 0);
    assert(g_khush.fast_gate == 63U);

    assert(khush_ctl_exec("tx_begin", out, sizeof(out)) == 0);
    assert(khush_ctl_exec("watch 10200 319 com.iso.alpha", out, sizeof(out)) == 0);
    assert(khush_ctl_exec("watch 10202 319 com.iso.beta", out, sizeof(out)) == 0);
    assert(khush_ctl_exec("watch 10201 63 com.deny.peer", out, sizeof(out)) == 0);
    assert(khush_ctl_exec("allow com.google.android.gms 10400", out, sizeof(out)) == 0);
    assert(khush_ctl_exec("allow com.google.android.trichromelibrary 10401", out, sizeof(out)) == 0);
    assert(khush_ctl_exec("allow com.peer.passkey 10402", out, sizeof(out)) == 0);
    assert(khush_ctl_exec("allow com.forced.hidden 10403", out, sizeof(out)) == 0);
    assert(khush_ctl_exec("hide 10403 com.forced.hidden", out, sizeof(out)) == 0);
    assert(khush_ctl_exec("hide 10300 com.explicit.hidden", out, sizeof(out)) == 0);
    assert(khush_ctl_exec("iso_pkg com.iso.alpha", out, sizeof(out)) == 0);
    assert(khush_ctl_exec("iso_pkg com.iso.beta", out, sizeof(out)) == 0);
    assert(khush_ctl_exec("iso_pkg com.other.userapp", out, sizeof(out)) == 0);
    assert(khush_ctl_exec("ino 266338402 900100 10200 1", out, sizeof(out)) == 0);
    assert(khush_ctl_exec("ino 266338402 900200 10202 1", out, sizeof(out)) == 0);
    assert(khush_ctl_exec("counts 2 1 0 5 3 1", out, sizeof(out)) == 0);
    assert(khush_ctl_exec("tx_commit", out, sizeof(out)) == 0);

    assert((g_khush.fast_gate & KHUSH_GATE_ALLOWLIST) != 0U);
    assert(khush_ctl_exec("status", out, sizeof(out)) == 0);
    assert(strstr(out, "allowed=4 iso=3") != NULL);

    assert(khush_ctl_exec("code 0 1 10", out, sizeof(out)) == 0);
    assert(khush_ctl_exec("code 0 2 11", out, sizeof(out)) == 0);
    assert(khush_ctl_exec("code 0 14 16", out, sizeof(out)) == 0);
    assert(khush_ctl_exec("code 0 23 34", out, sizeof(out)) == 0);
    assert(khush_ctl_exec("code 0 8 35", out, sizeof(out)) == 0);
    assert(khush_ctl_exec("code 0 12 36", out, sizeof(out)) == 0);

    struct parcel_writer w, reply_p;
    struct khush_binder_tx_data tr;
    int dead = 0;

    const char *visible_pkgs[] = { "com.iso.alpha", "android", "com.google.android.gms", "com.peer.passkey" };
    for (size_t i = 0; i < sizeof(visible_pkgs) / sizeof(visible_pkgs[0]); i++) {
        pw_init(&w);
        pw_iface_a11(&w, "android.content.pm.IPackageManager");
        pw_str16(&w, visible_pkgs[i]);
        memset(&tr, 0, sizeof(tr));
        tr.code = 10; tr.data_size = w.pos; tr.data_buffer = (uint64_t)(uintptr_t)w.buf;
        assert(khush_binder_plan_tx(10200U, 5100U, &tr, &dead) == 0);
    }
    const char *blocked_pkgs[] = { "com.other.userapp", "com.iso.beta", "com.explicit.hidden", "com.forced.hidden" };
    for (size_t i = 0; i < sizeof(blocked_pkgs) / sizeof(blocked_pkgs[0]); i++) {
        pw_init(&w);
        pw_iface_a11(&w, "android.content.pm.IPackageManager");
        pw_str16(&w, blocked_pkgs[i]);
        memset(&tr, 0, sizeof(tr));
        tr.code = 10; tr.data_size = w.pos; tr.data_buffer = (uint64_t)(uintptr_t)w.buf;
        assert(khush_binder_plan_tx(10200U, 5101U, &tr, &dead) == 1);
        assert(khush_binder_tid_has_patches(5101U) == 1);
        khush_binder_clear_kbuf_patches(5101U);
    }

    pw_init(&w);
    pw_iface_a11(&w, "android.content.pm.IPackageManager");
    pw_str16(&w, "com.other.userapp");
    memset(&tr, 0, sizeof(tr));
    tr.code = 10; tr.data_size = w.pos; tr.data_buffer = (uint64_t)(uintptr_t)w.buf;
    assert(khush_binder_plan_tx(10201U, 5102U, &tr, &dead) == 0);

    const uint32_t vis_uids[] = { 10200U, 1000U, 90050U, 10400U, 10402U };
    for (size_t i = 0; i < sizeof(vis_uids) / sizeof(vis_uids[0]); i++) {
        pw_init(&w);
        pw_iface_a11(&w, "android.content.pm.IPackageManager");
        pw_u32(&w, vis_uids[i]);
        memset(&tr, 0, sizeof(tr));
        tr.code = 11; tr.data_size = w.pos; tr.data_buffer = (uint64_t)(uintptr_t)w.buf;
        assert(khush_binder_plan_tx(10200U, 5103U, &tr, &dead) == 0);
    }
    const uint32_t blk_uids[] = { 10500U, 10202U, 10300U, 10403U };
    for (size_t i = 0; i < sizeof(blk_uids) / sizeof(blk_uids[0]); i++) {
        pw_init(&w);
        pw_iface_a11(&w, "android.content.pm.IPackageManager");
        pw_u32(&w, blk_uids[i]);
        memset(&tr, 0, sizeof(tr));
        tr.code = 11; tr.data_size = w.pos; tr.data_buffer = (uint64_t)(uintptr_t)w.buf;
        assert(khush_binder_plan_tx(10200U, 5104U, &tr, &dead) == 1);
        khush_binder_clear_kbuf_patches(5104U);
    }

    pw_init(&w);
    pw_iface_a11(&w, "android.content.pm.IPackageManager");
    pw_u32(&w, 0U); pw_u32(&w, 0U); pw_u32(&w, 0U);
    memset(&tr, 0, sizeof(tr));
    tr.code = 16; tr.data_size = w.pos; tr.data_buffer = (uint64_t)(uintptr_t)w.buf;
    assert(khush_binder_plan_tx(10200U, 5105U, &tr, &dead) == 1);

    pw_init(&reply_p);
    pw_u32(&reply_p, 0U); pw_u32(&reply_p, 1U); pw_u32(&reply_p, 100U);
    pw_str16(&reply_p, "android.content.pm.ApplicationInfo");
    pw_u32(&reply_p, 1U); pw_u32(&reply_p, 0U); pw_str8(&reply_p, NULL); pw_str8(&reply_p, "com.iso.alpha");
    pw_u32(&reply_p, 0); pw_u32(&reply_p, 0); pw_u32(&reply_p, 0); pw_u32(&reply_p, 0);
    pw_u32(&reply_p, 0xFFFFFFFFU); pw_u32(&reply_p, 0); pw_u32(&reply_p, (uint32_t)-10000);
    pw_u32(&reply_p, 0U);
    uint64_t roff = reply_p.pos;
    struct khush_flat_binder_obj fbo = { .type = 0x73682a85U, .handle = 77 };
    memcpy(reply_p.buf + reply_p.pos, &fbo, sizeof(fbo));
    reply_p.pos += sizeof(fbo);
    pw_u32(&reply_p, 0U);
    deliver_reply(10200U, 5105U, KHUSH_BR_REPLY, reply_p.buf, reply_p.pos, &roff, sizeof(roff));
    assert(khush_read_u32(reply_p.buf, 8U) == 96U);

    pw_init(&w);
    pw_iface_a11(&w, "android.content.pm.IPackageManager");
    memset(&tr, 0, sizeof(tr));
    tr.code = 34; tr.data_size = w.pos; tr.data_buffer = (uint64_t)(uintptr_t)w.buf;
    assert(khush_binder_plan_tx(10200U, 5106U, &tr, &dead) == 1);

    pw_init(&reply_p);
    pw_u32(&reply_p, 0U);
    pw_u32(&reply_p, 5U);
    pw_str16(&reply_p, "android");
    pw_str16(&reply_p, "com.iso.alpha");
    pw_str16(&reply_p, "com.google.android.gms");
    pw_str16(&reply_p, "com.other.userapp");
    pw_str16(&reply_p, "com.forced.hidden");
    deliver_reply(10200U, 5106U, KHUSH_BR_REPLY, reply_p.buf, reply_p.pos, NULL, 0);
    assert(khush_read_u32(reply_p.buf, 4U) == 3U);

    const char *vis_auth[] = { "settings", "com.google.android.gsf.gservices", "com.iso.alpha.fileprovider" };
    for (size_t i = 0; i < sizeof(vis_auth) / sizeof(vis_auth[0]); i++) {
        pw_init(&w);
        pw_iface_a11(&w, "android.content.pm.IPackageManager");
        pw_str16(&w, vis_auth[i]);
        memset(&tr, 0, sizeof(tr));
        tr.code = 35; tr.data_size = w.pos; tr.data_buffer = (uint64_t)(uintptr_t)w.buf;
        assert(khush_binder_plan_tx(10200U, 5107U, &tr, &dead) == 0);
    }
    const char *blk_auth[] = { "com.other.userapp.provider", "com.explicit.hidden.auth" };
    for (size_t i = 0; i < sizeof(blk_auth) / sizeof(blk_auth[0]); i++) {
        pw_init(&w);
        pw_iface_a11(&w, "android.content.pm.IPackageManager");
        pw_str16(&w, blk_auth[i]);
        memset(&tr, 0, sizeof(tr));
        tr.code = 35; tr.data_size = w.pos; tr.data_buffer = (uint64_t)(uintptr_t)w.buf;
        assert(khush_binder_plan_tx(10200U, 5108U, &tr, &dead) == 1);
        khush_binder_clear_kbuf_patches(5108U);
    }

    pw_init(&w);
    pw_iface_a11(&w, "android.content.pm.IPackageManager");
    memset(&tr, 0, sizeof(tr));
    tr.code = 36; tr.data_size = w.pos; tr.data_buffer = (uint64_t)(uintptr_t)w.buf;
    assert(khush_binder_plan_tx(10200U, 5109U, &tr, &dead) == 1);

    pw_init(&reply_p);
    pw_u32(&reply_p, 0U);
    pw_str8(&reply_p, "com.google.android.gms");
    pw_str8(&reply_p, "com.other.userapp");
    deliver_reply(10200U, 5109U, KHUSH_BR_REPLY, reply_p.buf, reply_p.pos, NULL, 0);
    assert(memmem(reply_p.buf, reply_p.pos, "com.google.android.gms", 22) != NULL);
    assert(memmem(reply_p.buf, reply_p.pos, "com.other.userapp", 17) == NULL);

    uint32_t iso_f = KHUSH_PROFILE_STRICT | KHUSH_FLAG_ALLOWLIST;
    assert(khush_match_resolved_path_for(10200U, iso_f, "/data/data/com.iso.alpha/files") == 0);
    assert(khush_match_resolved_path_for(10200U, iso_f, "/data/data/com.google.android.gms/files") == 0);
    assert(khush_match_resolved_path_for(10200U, iso_f,
           "/data/app/~~abc==/com.google.android.trichromelibrary_677807433-xyz==/base.apk") == 0);
    assert(khush_match_resolved_path_for(10200U, iso_f, "/data/data/com.other.userapp/files") == 1);
    assert(khush_match_resolved_path_for(10200U, iso_f, "/data/data/com.iso.beta/files") == 1);
    assert(khush_match_resolved_path_for(10200U, iso_f, "/data/data/com.forced.hidden/files") == 1);
    assert(khush_match_resolved_path_for(10201U, KHUSH_PROFILE_STRICT, "/data/data/com.other.userapp/files") == 0);
    assert(khush_match_resolved_path_for(10201U, KHUSH_PROFILE_STRICT, "/data/data/com.iso.beta/files") == 0);

    assert(khush_tid_set_dir_scope(9100U, "/data/data", 266338402U) == 1);
    assert(khush_should_hide_filldir(10200U, 9100U, 1001ULL, "com.iso.alpha", 13) == 0);
    assert(khush_should_hide_filldir(10200U, 9100U, 1002ULL, "com.google.android.gms", 22) == 0);
    assert(khush_should_hide_filldir(10200U, 9100U, 1003ULL, "com.other.userapp", 17) == 1);
    assert(khush_should_hide_filldir(10200U, 9100U, 1004ULL, "com.iso.beta", 12) == 1);
    assert(khush_should_hide_filldir(10200U, 9100U, 1005ULL, "com.forced.hidden", 17) == 1);
    assert(khush_should_hide_filldir(10201U, 9100U, 1003ULL, "com.other.userapp", 17) == 0);
    khush_tid_clear_dir_scope(9100U);

    assert(khush_is_hidden_ino_for(10200U, iso_f, 266338402U, 900100ULL) == 0);
    assert(khush_is_hidden_ino_for(10200U, iso_f, 266338402U, 900200ULL) == 1);
    assert(khush_is_hidden_ino_for(10202U, iso_f, 266338402U, 900200ULL) == 0);
    assert(khush_is_hidden_ino_for(10202U, iso_f, 266338402U, 900100ULL) == 1);
    assert(khush_is_hidden_ino_for(10201U, KHUSH_PROFILE_STRICT, 266338402U, 900100ULL) == 0);
    assert(khush_is_hidden_ino_for(10201U, KHUSH_PROFILE_STRICT, 266338402U, 900200ULL) == 0);

    assert(khush_should_hide_prio(10200U, KHUSH_PRIO_USER, 10200, KHUSH_PRIO_USER) == 0);
    assert(khush_should_hide_prio(10200U, KHUSH_PRIO_USER, 1000, KHUSH_PRIO_USER) == 0);
    assert(khush_should_hide_prio(10200U, KHUSH_PRIO_USER, 90050, KHUSH_PRIO_USER) == 0);
    assert(khush_should_hide_prio(10200U, KHUSH_PRIO_USER, 10400, KHUSH_PRIO_USER) == 0);
    assert(khush_should_hide_prio(10200U, KHUSH_PRIO_USER, 10500, KHUSH_PRIO_USER) == 1);
    assert(khush_should_hide_prio(10200U, KHUSH_PRIO_USER, 10202, KHUSH_PRIO_USER) == 1);
    assert(khush_should_hide_prio(10200U, KHUSH_PRIO_USER, 10403, KHUSH_PRIO_USER) == 1);
    assert(khush_should_hide_prio(10201U, KHUSH_PRIO_USER, 10500, KHUSH_PRIO_USER) == 0);
    assert(khush_should_hide_prio(10201U, KHUSH_PRIO_USER, 10202, KHUSH_PRIO_USER) == 0);

    assert(g_khush.bank_readers[0] == 0 && g_khush.bank_readers[1] == 0);
    printf("[PASS] visibility_modes_and_gates\n");
}

static void test_debug_trace_ring(void)
{
    khush_policy_init();
    khush_binder_state_init();
    char out[512];
#ifdef KHUSH_DEBUG
    assert(khush_ctl_exec("status", out, sizeof(out)) == 0);
    assert(strstr(out, "debug=1 trace_seq=0") != NULL);

    KHUSH_TRACE(KHUSH_TEV_VFS, KHUSH_TACT_HIDE, 10200U, 11U, 0U,
                "/data/user/0/com.very.long.example.package.hidden.name/files", 0U);
    KHUSH_TRACE(KHUSH_TEV_DENTS, KHUSH_TACT_HIDE, 10200U, 1U, 2U, "bad\nname\r\x01ok", 12U);

    assert(khush_ctl_exec("trace 0", out, sizeof(out)) == 0);
    assert(strncmp(out, "next=2\n", 7) == 0);
    assert(strstr(out, "vfs hide u=10200") != NULL);
    assert(strstr(out, "hidden.name/files") != NULL);
    assert(strstr(out, "bad?name??ok") != NULL);

    assert(khush_ctl_exec("trace 2", out, sizeof(out)) == 0);
    assert(strncmp(out, "eof seq=2", 9) == 0);

    for (uint32_t i = 0; i < KHUSH_TRACE_SLOTS + 10U; i++) {
        KHUSH_TRACE(KHUSH_TEV_BINDER, KHUSH_TACT_SKIP, 10200U, 0U, i, NULL, 0U);
    }
    assert(khush_ctl_exec("trace 0", out, sizeof(out)) == 0);
    assert(strstr(out, "drop=12") != NULL);

    uint32_t cursor = 0, pages = 0;
    while (pages < 80U) {
        char cmd[32];
        snprintf(cmd, sizeof(cmd), "trace %u", cursor);
        assert(khush_ctl_exec(cmd, out, sizeof(out)) == 0);
        if (strncmp(out, "eof", 3) == 0) break;
        assert(strncmp(out, "next=", 5) == 0);
        uint32_t nxt = (uint32_t)strtoul(out + 5, NULL, 10);
        assert(nxt > cursor);
        cursor = nxt;
        pages++;
    }
    assert(pages < 80U && cursor == KHUSH_TRACE_SLOTS + 12U);

    assert(khush_ctl_exec("trace_clear", out, sizeof(out)) == 0);
    assert(khush_ctl_exec("trace 0", out, sizeof(out)) == 0);
    assert(strncmp(out, "eof seq=0", 9) == 0);
#else
    assert(khush_ctl_exec("status", out, sizeof(out)) == 0);
    assert(strstr(out, "debug=") == NULL);
    assert(khush_ctl_exec("trace 0", out, sizeof(out)) != 0);
    assert(strstr(out, "debug disabled") != NULL);
    assert(khush_ctl_exec("trace_clear", out, sizeof(out)) != 0);
#endif
    printf("[PASS] debug_trace_ring\n");
}

static size_t append_dirent64(uint8_t *buf, size_t pos, size_t cap,
                              uint64_t ino, int64_t off, uint8_t type, const char *name)
{
    size_t nlen = strlen(name) + 1U;
    size_t reclen = (offsetof(struct khush_linux_dirent64, d_name) + nlen + 7U) & ~7U;
    assert(pos + reclen <= cap);
    memset(buf + pos, 0, reclen);
    uint16_t rl = (uint16_t)reclen;
    memcpy(buf + pos, &ino, 8U);
    memcpy(buf + pos + 8U, &off, 8U);
    memcpy(buf + pos + 16U, &rl, 2U);
    buf[pos + 18U] = type;
    memcpy(buf + pos + 19U, name, nlen);
    return pos + reclen;
}

static int dirent64_contains(const uint8_t *buf, size_t len, const char *target)
{
    size_t pos = 0;
    while (pos + 20U <= len) {
        uint16_t rl = 0;
        memcpy(&rl, buf + pos + 16U, 2U);
        assert(rl >= 20U && pos + rl <= len);
        if (strcmp((const char *)(buf + pos + 19U), target) == 0) return 1;
        pos += rl;
    }
    assert(pos == len);
    return 0;
}

static void test_inode_generation(void)
{
    khush_policy_init();
    khush_binder_state_init();
    char out[256];

    assert(khush_ctl_exec("tx_begin", out, sizeof(out)) == 0);
    assert(khush_ctl_exec("watch 10200 11 com.watch.gen", out, sizeof(out)) == 0);
    assert(khush_ctl_exec("ino 266338402 424242 0 0 777", out, sizeof(out)) == 0);
    assert(khush_ctl_exec("ino 266338402 525252 0 0 0", out, sizeof(out)) == 0);
    assert(khush_ctl_exec("tx_commit", out, sizeof(out)) == 0);

    assert(khush_is_hidden_ino_gen_for(10200U, KHUSH_PROFILE_STANDARD, 266338402U, 424242ULL, 777U) == 1);
    assert(khush_is_hidden_ino_gen_for(10200U, KHUSH_PROFILE_STANDARD, 266338402U, 424242ULL, 778U) == 0);
    assert(khush_is_hidden_ino_gen_for(10200U, KHUSH_PROFILE_STANDARD, 266338402U, 424242ULL, 0U) == 1);
    assert(khush_is_hidden_ino_gen_for(10200U, KHUSH_PROFILE_STANDARD, 266338402U, 525252ULL, 12345U) == 1);
    assert(khush_is_hidden_ino_gen_for(10200U, KHUSH_PROFILE_STANDARD, 266338402U, 525252ULL, 0U) == 1);

    assert(khush_ctl_exec("ino 266338402 424242 0 0 888", out, sizeof(out)) == 0);
    assert(khush_is_hidden_ino_gen_for(10200U, KHUSH_PROFILE_STANDARD, 266338402U, 424242ULL, 777U) == 0);
    assert(khush_is_hidden_ino_gen_for(10200U, KHUSH_PROFILE_STANDARD, 266338402U, 424242ULL, 888U) == 1);
    printf("[PASS] inode_generation\n");
}

static void test_dirent_buffer_compaction(void)
{
    khush_policy_init();
    khush_binder_state_init();
    char out[256];

    assert(khush_ctl_exec("tx_begin", out, sizeof(out)) == 0);
    assert(khush_ctl_exec("watch 10200 11 com.watch.dir", out, sizeof(out)) == 0);
    assert(khush_ctl_exec("hide 10300 com.hidden.first", out, sizeof(out)) == 0);
    assert(khush_ctl_exec("hide 10301 com.hidden.mid", out, sizeof(out)) == 0);
    assert(khush_ctl_exec("hide 10302 com.hidden.last", out, sizeof(out)) == 0);
    assert(khush_ctl_exec("ino 266338402 999999 0 0 0", out, sizeof(out)) == 0);
    assert(khush_ctl_exec("tx_commit", out, sizeof(out)) == 0);

    uint8_t buf[32768];
    size_t len = 0;
    len = append_dirent64(buf, len, sizeof(buf), 1ULL, 1, 4, "com.hidden.first");
    len = append_dirent64(buf, len, sizeof(buf), 2ULL, 2, 4, ".");
    len = append_dirent64(buf, len, sizeof(buf), 3ULL, 3, 4, "..");
    len = append_dirent64(buf, len, sizeof(buf), 4ULL, 4, 4, "com.visible.a");
    len = append_dirent64(buf, len, sizeof(buf), 5ULL, 5, 4, "com.hidden.mid");
    len = append_dirent64(buf, len, sizeof(buf), 999999ULL, 6, 4, "com.ino.alias");
    len = append_dirent64(buf, len, sizeof(buf), 7ULL, 7, 4, "com.visible.b");
    len = append_dirent64(buf, len, sizeof(buf), 8ULL, 8, 4, "com.hidden.last");

    size_t new_len = len;
    assert(khush_filter_dirents_user(10200U, KHUSH_PROFILE_STANDARD, 0ULL,
                                     "/data/data", 266338402U, buf, len, &new_len) == 1);
    assert(new_len < len);
    assert(!dirent64_contains(buf, new_len, "com.hidden.first"));
    assert(!dirent64_contains(buf, new_len, "com.hidden.mid"));
    assert(!dirent64_contains(buf, new_len, "com.ino.alias"));
    assert(!dirent64_contains(buf, new_len, "com.hidden.last"));
    assert(dirent64_contains(buf, new_len, "."));
    assert(dirent64_contains(buf, new_len, ".."));
    assert(dirent64_contains(buf, new_len, "com.visible.a"));
    assert(dirent64_contains(buf, new_len, "com.visible.b"));

    /* Unrelated directory -> zero-copy fast skip */
    assert(khush_filter_dirents_user(10200U, KHUSH_PROFILE_STANDARD, 0ULL,
                                     "/system/bin", 12345U, buf, new_len, &new_len) == 0);

    /* Corrupt d_reclen = 0 -> must not loop or crash */
    uint8_t bad[64];
    memset(bad, 0, sizeof(bad));
    size_t bad_len = sizeof(bad);
    assert(khush_filter_dirents_user(10200U, KHUSH_PROFILE_STANDARD, 0ULL,
                                     "/data/data", 266338402U, bad, sizeof(bad), &bad_len) == 0);

    /* 400-entry stress buffer */
    len = 0;
    for (int i = 0; i < 400; i++) {
        char nm[48];
        if (i % 40 == 0) snprintf(nm, sizeof(nm), "com.hidden.mid");
        else             snprintf(nm, sizeof(nm), "com.app.item%03d", i);
        len = append_dirent64(buf, len, sizeof(buf), (uint64_t)(1000 + i), i + 1, 4, nm);
    }
    new_len = len;
    assert(khush_filter_dirents_user(10200U, KHUSH_PROFILE_STANDARD, 0ULL,
                                     "/data/data", 266338402U, buf, len, &new_len) == 1);
    assert(!dirent64_contains(buf, new_len, "com.hidden.mid"));
    assert(dirent64_contains(buf, new_len, "com.app.item001"));
    assert(dirent64_contains(buf, new_len, "com.app.item399"));

    printf("[PASS] dirent_buffer_compaction\n");
}

static volatile int g_stress_stop;

static void *stress_reader_fn(void *arg)
{
    uint32_t id = (uint32_t)(uintptr_t)arg;
    uint32_t uid = 10200U + (id & 3U);
    uint8_t dbuf[256];
    for (int i = 0; i < 20000; i++) {
        uint32_t wf = khush_get_watch_flags(uid);
        (void)khush_match_resolved_path_for(uid, wf, "/data/data/com.stress.hidden/files");
        (void)khush_match_resolved_path_for(uid, wf, "/data/data/com.android.settings/files");
        (void)khush_is_hidden_ino_gen_for(uid, wf, 266338402U, 700000ULL + (uint64_t)(i & 15), 55U);
        (void)khush_should_hide_prio(uid, KHUSH_PRIO_USER, 10300, KHUSH_PRIO_USER);
        if ((i & 63) == 0) {
            size_t dl = 0;
            dl = append_dirent64(dbuf, dl, sizeof(dbuf), 1ULL, 1, 4, "com.stress.hidden");
            dl = append_dirent64(dbuf, dl, sizeof(dbuf), 2ULL, 2, 4, "com.visible.ok");
            size_t out_l = dl;
            (void)khush_filter_dirents_user(uid, wf, 0ULL, "/data/data", 266338402U, dbuf, dl, &out_l);
            KHUSH_TRACE(KHUSH_TEV_VFS, KHUSH_TACT_HIDE, uid, (uint32_t)i, 0U, "stress", 6U);
        }
    }
    return NULL;
}

static void *stress_writer_fn(void *arg)
{
    (void)arg;
    char out[512];
    for (int i = 0; i < 200 && !__atomic_load_n(&g_stress_stop, __ATOMIC_RELAXED); i++) {
        (void)khush_ctl_exec("tx_begin", out, sizeof(out));
        (void)khush_ctl_exec("watch 10200 63 com.watch.a", out, sizeof(out));
        (void)khush_ctl_exec("watch 10201 319 com.watch.b", out, sizeof(out));
        (void)khush_ctl_exec("hide 10300 com.stress.hidden", out, sizeof(out));
        (void)khush_ctl_exec("allow com.android.settings 10400", out, sizeof(out));
        (void)khush_ctl_exec("ino 266338402 700000 0 0 55", out, sizeof(out));
        (void)khush_ctl_exec("tx_commit", out, sizeof(out));
        if ((i & 7) == 0) {
            (void)khush_ctl_exec("enable 0", out, sizeof(out));
            (void)khush_ctl_exec("enable 1", out, sizeof(out));
        }
        (void)khush_ctl_exec("status", out, sizeof(out));
    }
    return NULL;
}

static void test_multithread_policy_stress(void)
{
    khush_policy_init();
    khush_binder_state_init();
    __atomic_store_n(&g_stress_stop, 0, __ATOMIC_RELEASE);

    pthread_t readers[6], writer;
    assert(pthread_create(&writer, NULL, stress_writer_fn, NULL) == 0);
    for (int i = 0; i < 6; i++) {
        assert(pthread_create(&readers[i], NULL, stress_reader_fn, (void *)(uintptr_t)i) == 0);
    }
    for (int i = 0; i < 6; i++) assert(pthread_join(readers[i], NULL) == 0);
    __atomic_store_n(&g_stress_stop, 1, __ATOMIC_RELEASE);
    assert(pthread_join(writer, NULL) == 0);

    assert(g_khush.bank_readers[0] == 0 && g_khush.bank_readers[1] == 0);
    printf("[PASS] multithread_policy_stress\n");
}

static void pw_appinfo_item(struct parcel_writer *w, const char *pkg, uint32_t tail_magic)
{
    pw_u32(w, 1U);
    pw_u32(w, 0U);
    pw_str8(w, NULL);
    pw_str8(w, pkg);
    pw_u32(w, 0U); pw_u32(w, 0U); pw_u32(w, 0U); pw_u32(w, 0U);
    pw_u32(w, 0xFFFFFFFFU);
    pw_u32(w, 0U);
    pw_u32(w, (uint32_t)-10000);
    pw_u32(w, tail_magic);
}

static void test_v02_beta2_regressions(void)
{
    char out[256];
    khush_policy_init();
    khush_binder_state_init();
    assert(khush_ctl_exec("code 0 1 10", out, sizeof(out)) == 0);  /* getPackageInfo (PKG_ARG0) */
    assert(khush_ctl_exec("code 0 14 16", out, sizeof(out)) == 0); /* getInstalledApplications (BULK_APPS) */
    assert(khush_ctl_exec("code 0 4 17", out, sizeof(out)) == 0);  /* getPackagesHoldingPermissions / BULK_FLAGS */
    assert(khush_ctl_exec("code 0 9 23", out, sizeof(out)) == 0);  /* queryIntentActivities (INTENT) */
    assert(khush_ctl_exec("intent_ext 1", out, sizeof(out)) == 0);
    assert(khush_ctl_exec("uri_flat 1", out, sizeof(out)) == 0);
    assert(khush_ctl_exec("tx_begin", out, sizeof(out)) == 0);
    assert(khush_ctl_exec("watch 10600 63 com.watcher.app", out, sizeof(out)) == 0);
    assert(khush_ctl_exec("hide 10700 com.secret.tool", out, sizeof(out)) == 0);
    assert(khush_ctl_exec("ino 266338402 990001 0 0 2147483649", out, sizeof(out)) == 0);
    assert(khush_ctl_exec("counts 1 0 0 1 0 0", out, sizeof(out)) == 0);
    assert(khush_ctl_exec("tx_commit", out, sizeof(out)) == 0);

    /* 1. High-bit i_generation (>= 0x80000000U) */
    assert(khush_is_hidden_ino_gen_for(10600U, 63U, 266338402U, 990001ULL, 0x80000001U) == 1);
    assert(khush_is_hidden_ino_gen_for(10600U, 63U, 266338402U, 990001ULL, 0x80000002U) == 0);

    /* 2. Android 14-17 BaseParceledListSlice retriever: writeNoException() at offset 0 */
    struct parcel_writer w, reply_p;
    struct khush_binder_tx_data tr;
    int dead = 0;

    pw_init(&w);
    pw_iface_a11(&w, "android.content.pm.IPackageManager");
    pw_u32(&w, 0U); pw_u32(&w, 0U); pw_u32(&w, 0U);
    memset(&tr, 0, sizeof(tr));
    tr.code = 16U; tr.data_size = w.pos; tr.data_buffer = (uint64_t)(uintptr_t)w.buf;
    assert(khush_binder_plan_tx(10600U, 6101U, &tr, &dead) == 1);

    pw_init(&reply_p);
    pw_u32(&reply_p, 0U); pw_u32(&reply_p, 1U); pw_u32(&reply_p, 100U);
    pw_str16(&reply_p, "android.content.pm.ApplicationInfo");
    pw_appinfo_item(&reply_p, "com.visible.a", 0x11111111U);
    pw_u32(&reply_p, 0U);
    uint64_t roff = reply_p.pos;
    struct khush_flat_binder_obj fbo = { .type = 0x73682a85U, .handle = 88U };
    memcpy(reply_p.buf + reply_p.pos, &fbo, sizeof(fbo));
    reply_p.pos += sizeof(fbo);
    pw_u32(&reply_p, 0U);
    deliver_reply(10600U, 6101U, KHUSH_BR_REPLY, reply_p.buf, reply_p.pos, &roff, sizeof(roff));
    assert(khush_read_u32(reply_p.buf, 8U) == 99U);

    uint32_t req_i = 1U;
    memset(&tr, 0, sizeof(tr));
    tr.target = 88ULL; tr.code = 1U; tr.data_size = 4ULL; tr.data_buffer = (uint64_t)(uintptr_t)&req_i;
    assert(khush_binder_plan_tx(10600U, 6101U, &tr, &dead) == 1);
    assert(dead == 0);

    uint64_t exc_before = g_khush.stats.slice_excised;
    uint64_t rep_before = g_khush.stats.reply_hushed;
    pw_init(&reply_p);
    pw_u32(&reply_p, 0U); /* Android 14+ writeNoException() */
    pw_appinfo_item(&reply_p, "com.secret.tool", 0xAAAA5555U);
    pw_appinfo_item(&reply_p, "com.visible.b", 0x22223333U);
    pw_u32(&reply_p, 0U); /* trailing 0 marker */
    deliver_reply(10600U, 6101U, KHUSH_BR_REPLY, reply_p.buf, reply_p.pos, NULL, 0ULL);
    assert(g_khush.stats.slice_excised == exc_before + 1ULL);
    assert(g_khush.stats.reply_hushed == rep_before);
    assert(khush_read_u32(reply_p.buf, 0U) == 0U);
    assert(khush_read_u32(reply_p.buf, 4U) == 1U);

    /* 3. Final retriever batch (NO trailing 0 marker, non-zero final word preserved) */
    req_i = 2U;
    memset(&tr, 0, sizeof(tr));
    tr.target = 88ULL; tr.code = 1U; tr.data_size = 4ULL; tr.data_buffer = (uint64_t)(uintptr_t)&req_i;
    assert(khush_binder_plan_tx(10600U, 6101U, &tr, &dead) == 1);
    assert(dead == 0);

    exc_before = g_khush.stats.slice_excised;
    rep_before = g_khush.stats.reply_hushed;
    pw_init(&reply_p);
    pw_u32(&reply_p, 0U); /* writeNoException() */
    pw_appinfo_item(&reply_p, "com.secret.tool", 0xDEADBEEFU);
    uint32_t vis_start = reply_p.pos;
    pw_appinfo_item(&reply_p, "com.visible.c", 0x12345678U);
    uint32_t vis_len = reply_p.pos - vis_start;
    /* Intentionally NO trailing 0 word */
    deliver_reply(10600U, 6101U, KHUSH_BR_REPLY, reply_p.buf, reply_p.pos, NULL, 0ULL);
    assert(g_khush.stats.slice_excised == exc_before + 1ULL);
    assert(g_khush.stats.reply_hushed == rep_before);
    /* Survived item moved to offset 4, final magic word intact, 0 marker placed at 4 + vis_len */
    assert(khush_read_u32(reply_p.buf, 4U + vis_len - 4U) == 0x12345678U);
    assert(khush_read_u32(reply_p.buf, 4U + vis_len) == 0U);

    /* 4. Android 14-17 flat Uri inside Intent (OpaqueUri TYPE_ID=2 and HierarchicalUri TYPE_ID=3) */
    for (int flat_cfg = 0; flat_cfg <= 1; flat_cfg++) {
        assert(khush_ctl_exec(flat_cfg ? "uri_flat 1" : "uri_flat 0", out, sizeof(out)) == 0);
        pw_init(&w);
        pw_iface_a11(&w, "android.content.pm.IPackageManager");
        pw_u32(&w, 1U);
        pw_str8(&w, "android.intent.action.VIEW");
        pw_u32(&w, 3U); /* HierarchicalUri */
        pw_str8(&w, "https://example.com/item");
        pw_str8(&w, NULL); /* mType */
        pw_str8(&w, NULL); /* mIdentifier */
        pw_u32(&w, 0U);    /* mFlags */
        pw_u32(&w, 0U);    /* mExtendedFlags */
        pw_str8(&w, "com.secret.tool"); /* mPackage */
        pw_str16(&w, NULL); /* mComponent */
        memset(&tr, 0, sizeof(tr));
        tr.code = 23U; tr.data_size = w.pos; tr.data_buffer = (uint64_t)(uintptr_t)w.buf;
        uint64_t ih_before = g_khush.stats.intent_rewritten;
        assert(khush_binder_plan_tx(10600U, 6102U, &tr, &dead) == 1);
        assert(g_khush.stats.intent_rewritten == ih_before + 1ULL);
        assert(khush_binder_tid_has_patches(6102U) == 1);
        khush_binder_clear_kbuf_patches(6102U);

        /* OpaqueUri TYPE_ID=2 */
        pw_init(&w);
        pw_iface_a11(&w, "android.content.pm.IPackageManager");
        pw_u32(&w, 1U);
        pw_str8(&w, "android.intent.action.DELETE");
        pw_u32(&w, 2U); /* OpaqueUri */
        pw_str8(&w, "package:com.secret.tool");
        pw_str8(&w, NULL); pw_str8(&w, NULL);
        pw_u32(&w, 0U); pw_u32(&w, 0U);
        pw_str8(&w, "com.secret.tool");
        pw_str16(&w, NULL);
        tr.data_size = w.pos; tr.data_buffer = (uint64_t)(uintptr_t)w.buf;
        ih_before = g_khush.stats.intent_rewritten;
        assert(khush_binder_plan_tx(10600U, 6103U, &tr, &dead) == 1);
        assert(g_khush.stats.intent_rewritten == ih_before + 1ULL);
        khush_binder_clear_kbuf_patches(6103U);
    }

    /* Legacy Android 12-13 OpaqueUri (uri_flat=0, 2 Parts) still works */
    assert(khush_ctl_exec("uri_flat 0", out, sizeof(out)) == 0);
    pw_init(&w);
    pw_iface_a11(&w, "android.content.pm.IPackageManager");
    pw_u32(&w, 1U);
    pw_str8(&w, "android.intent.action.VIEW");
    pw_u32(&w, 2U); /* Legacy OpaqueUri */
    pw_str8(&w, "package");
    pw_u32(&w, 1U); pw_str8(&w, "com.secret.tool"); /* ssp Part (ENCODED=1) */
    pw_u32(&w, 2U); pw_str8(&w, NULL);              /* frag Part (NULL -> DECODED=2 + null) */
    pw_str8(&w, NULL); pw_str8(&w, NULL);
    pw_u32(&w, 0U); pw_u32(&w, 0U);
    pw_str8(&w, "com.secret.tool");
    pw_str16(&w, NULL);
    memset(&tr, 0, sizeof(tr));
    tr.code = 23U; tr.data_size = w.pos; tr.data_buffer = (uint64_t)(uintptr_t)w.buf;
    uint64_t ih_leg = g_khush.stats.intent_rewritten;
    assert(khush_binder_plan_tx(10600U, 6104U, &tr, &dead) == 1);
    assert(g_khush.stats.intent_rewritten == ih_leg + 1ULL);
    khush_binder_clear_kbuf_patches(6104U);

    /* 5. STRIP_BULK must NOT corrupt getPackagesHoldingPermissions(String[] perms, long flags, int userId) */
    pw_init(&w);
    pw_iface_a11(&w, "android.content.pm.IPackageManager");
    pw_u32(&w, 1U);
    pw_str16(&w, "android.permission.INTERNET");
    pw_u32(&w, 0x00002200U); pw_u32(&w, 0U); pw_u32(&w, 0U);
    memset(&tr, 0, sizeof(tr));
    tr.code = 17U; tr.data_size = w.pos; tr.data_buffer = (uint64_t)(uintptr_t)w.buf;
    uint64_t bs_before = g_khush.stats.bulk_stripped;
    assert(khush_binder_plan_tx(10600U, 6105U, &tr, &dead) == 1);
    assert(g_khush.stats.bulk_stripped == bs_before);
    assert(khush_binder_tid_has_patches(6105U) == 0);

    /* Short BULK_FLAGS (getPersistentApplications: flags + userId, rem == 8) still strips */
    pw_init(&w);
    pw_iface_a11(&w, "android.content.pm.IPackageManager");
    pw_u32(&w, 0x00002200U); pw_u32(&w, 0U);
    tr.data_size = w.pos; tr.data_buffer = (uint64_t)(uintptr_t)w.buf;
    assert(khush_binder_plan_tx(10600U, 6106U, &tr, &dead) == 1);
    assert(g_khush.stats.bulk_stripped == bs_before + 1ULL);
    assert(khush_binder_tid_has_patches(6106U) == 1);
    khush_binder_clear_kbuf_patches(6106U);

    /* 6. Rust Binder (is_rust=1): BC_TRANSACTION request patch + restore + dead_target + BR_REPLY */
    pw_init(&w);
    pw_iface_a11(&w, "android.content.pm.IPackageManager");
    pw_str16(&w, "com.secret.tool");
    pw_u32(&w, 0U);
    uint8_t orig_req[256];
    assert(w.pos <= sizeof(orig_req));
    memcpy(orig_req, w.buf, w.pos);

    struct { uint32_t cmd; struct khush_binder_tx_data tr; } __attribute__((packed)) bc_pkt;
    memset(&bc_pkt, 0, sizeof(bc_pkt));
    bc_pkt.cmd = KHUSH_BC_TRANSACTION;
    bc_pkt.tr.target = 1ULL;
    bc_pkt.tr.code = 10U;
    bc_pkt.tr.data_size = w.pos;
    bc_pkt.tr.data_buffer = (uint64_t)(uintptr_t)w.buf;

    struct khush_binder_write_read bwr;
    memset(&bwr, 0, sizeof(bwr));
    bwr.write_buffer = (uint64_t)(uintptr_t)&bc_pkt;
    bwr.write_size = sizeof(bc_pkt);

    uint64_t pkg_before = g_khush.stats.pkg_rewritten;
    struct khush_ioctl_ctx rctx;
    assert(khush_binder_on_ioctl_enter_ex(10600U, 6201U, &bwr, 0, 1, &rctx) == 1);
    assert(g_khush.stats.pkg_rewritten == pkg_before + 1ULL);
    /* Userspace buffer MUST be patched during ioctl */
    assert(memcmp(w.buf, orig_req, w.pos) != 0);
    /* Userspace buffer MUST be byte-for-byte restored on ioctl exit */
    khush_binder_on_ioctl_exit(10600U, &rctx);
    assert(memcmp(w.buf, orig_req, w.pos) == 0);

    /* Rust Binder BC_TRANSACTION_SG dead_target rewrite + restore */
    pw_init(&w);
    pw_iface_a11(&w, "android.content.pm.IPackageManager");
    pw_u32(&w, 0U); pw_u32(&w, 0U); pw_u32(&w, 0U);
    memset(&bc_pkt, 0, sizeof(bc_pkt));
    bc_pkt.cmd = KHUSH_BC_TRANSACTION;
    bc_pkt.tr.target = 1ULL; bc_pkt.tr.code = 16U;
    bc_pkt.tr.data_size = w.pos; bc_pkt.tr.data_buffer = (uint64_t)(uintptr_t)w.buf;

    pw_init(&reply_p);
    pw_u32(&reply_p, 0U); pw_u32(&reply_p, 1U); pw_u32(&reply_p, 2U);
    pw_str16(&reply_p, "android.content.pm.ApplicationInfo");
    pw_appinfo_item(&reply_p, "com.secret.tool", 0xCAFEBABEU);
    pw_u32(&reply_p, 0U);
    roff = reply_p.pos;
    fbo.handle = 99U;
    memcpy(reply_p.buf + reply_p.pos, &fbo, sizeof(fbo));
    reply_p.pos += sizeof(fbo);
    pw_u32(&reply_p, 0U);

    struct { uint32_t cmd; struct khush_binder_tx_data tr; } __attribute__((packed)) br_pkt;
    memset(&br_pkt, 0, sizeof(br_pkt));
    br_pkt.cmd = KHUSH_BR_REPLY;
    br_pkt.tr.data_buffer = (uint64_t)(uintptr_t)reply_p.buf;
    br_pkt.tr.data_size = reply_p.pos;
    br_pkt.tr.data_offsets = (uint64_t)(uintptr_t)&roff;
    br_pkt.tr.offsets_size = sizeof(roff);

    memset(&bwr, 0, sizeof(bwr));
    bwr.write_buffer = (uint64_t)(uintptr_t)&bc_pkt;
    bwr.write_size = sizeof(bc_pkt);
    bwr.read_buffer = (uint64_t)(uintptr_t)&br_pkt;
    bwr.read_size = sizeof(br_pkt);
    exc_before = g_khush.stats.slice_excised;
    assert(khush_binder_on_ioctl_enter_ex(10600U, 6202U, &bwr, 0, 1, &rctx) == 1);
    bwr.write_consumed = sizeof(bc_pkt);
    bwr.read_consumed = sizeof(br_pkt);
    khush_binder_on_ioctl_exit(10600U, &rctx);
    assert(g_khush.stats.slice_excised == exc_before + 1ULL);

    /* Now client asks retriever handle=99 for index=1 with orig_N=2, excised=1 -> dead_target! */
    struct {
        uint32_t cmd;
        struct khush_binder_tx_data tr;
        uint64_t buffers_size;
    } __attribute__((packed)) bc_sg;
    memset(&bc_sg, 0, sizeof(bc_sg));
    uint32_t dead_idx = 1U;
    bc_sg.cmd = KHUSH_BC_TRANSACTION_SG;
    bc_sg.tr.target = 99ULL;
    bc_sg.tr.code = 1U;
    bc_sg.tr.data_size = 4ULL;
    bc_sg.tr.data_buffer = (uint64_t)(uintptr_t)&dead_idx;
    memset(&bwr, 0, sizeof(bwr));
    bwr.write_buffer = (uint64_t)(uintptr_t)&bc_sg;
    bwr.write_size = sizeof(bc_sg);
    assert(khush_binder_on_ioctl_enter_ex(10600U, 6202U, &bwr, 0, 1, &rctx) == 1);
    assert(bc_sg.tr.target == 0x7FFFFFFFULL);
    khush_binder_on_ioctl_exit(10600U, &rctx);
    assert(bc_sg.tr.target == 99ULL);

    printf("[PASS] v02_beta2_regressions\n");
}

static void pw_pkginfo_null_app(struct parcel_writer *w, const char *pkg, uint32_t magic_tail)
{
    pw_u32(w, 1U);                /* non-null PackageInfo */
    pw_str8(w, pkg);              /* packageName */
    pw_u32(w, 0xFFFFFFFFU);       /* splitNames = null */
    pw_u32(w, 1U); pw_u32(w, 0U); /* versionCode + longVersionCodeHi */
    pw_str8(w, "1.0");            /* versionName */
    pw_u32(w, 0U);                /* baseRevisionCode */
    pw_u32(w, 0xFFFFFFFFU);       /* splitRevisionCodes = null */
    pw_str8(w, NULL);             /* sharedUserId = null */
    pw_u32(w, 0U);                /* sharedUserLabel */
    pw_u32(w, 0U);                /* applicationInfo = null (APEX/archived) */
    /* firstInstallTime (8B) + lastUpdateTime (8B) */
    uint64_t ts = 1700000000000ULL;
    pw_u32(w, (uint32_t)(ts & 0xFFFFFFFFULL));
    pw_u32(w, (uint32_t)(ts >> 32));
    pw_u32(w, (uint32_t)(ts & 0xFFFFFFFFULL));
    pw_u32(w, (uint32_t)(ts >> 32));
    pw_u32(w, 0xFFFFFFFFU);       /* gids = null (-1) */
    pw_u32(w, magic_tail);
}

static void test_v02_beta4_regressions(void)
{
    char out[512];
    khush_policy_init();
    khush_binder_state_init();
    g_khush.binder_active = 3;
    g_khush.vfs_mode = 3;
    g_khush.dents_active = 1;
    g_khush.prio_mask = 15;
    g_khush.writev_active = 1;

    /* 1. Self-hiding protection [SEC-03] across every lookup layer */
    assert(khush_ctl_exec("tx_begin", out, sizeof(out)) == 0);
    assert(khush_ctl_exec("watch 10700 63 com.self.app", out, sizeof(out)) == 0);
    assert(khush_ctl_exec("hide 10700 com.self.app", out, sizeof(out)) == 0);
    assert(khush_ctl_exec("hide 10701 com.other.hidden", out, sizeof(out)) == 0);
    assert(khush_ctl_exec("ino 266338402 770001 10700 0 11", out, sizeof(out)) == 0);
    assert(khush_ctl_exec("ino 266338402 770002 10701 0 12", out, sizeof(out)) == 0);
    assert(khush_ctl_exec("tx_commit", out, sizeof(out)) == 0);

    uint64_t skey = 0ULL;
    uint32_t wf = khush_get_watch_info(10700U, &skey);
    assert(wf == 63U && skey != 0ULL);
    assert(khush_is_pkg_hidden_for_u8(wf, skey, (const uint8_t *)"com.self.app", 12U) == 0);
    assert(khush_is_pkg_hidden_for_u8(wf, skey, (const uint8_t *)"com.other.hidden", 16U) == 1);

    uint16_t self_u16[16], other_u16[20], self_auth[32], other_auth[32];
    const char *s_self = "com.self.app";
    const char *s_oth  = "com.other.hidden";
    const char *s_sauth = "com.self.app.fileprovider";
    const char *s_oauth = "com.other.hidden.fileprovider";
    for (size_t i = 0; i < strlen(s_self); i++) self_u16[i] = (uint16_t)s_self[i];
    for (size_t i = 0; i < strlen(s_oth); i++) other_u16[i] = (uint16_t)s_oth[i];
    for (size_t i = 0; i < strlen(s_sauth); i++) self_auth[i] = (uint16_t)s_sauth[i];
    for (size_t i = 0; i < strlen(s_oauth); i++) other_auth[i] = (uint16_t)s_oauth[i];
    assert(khush_is_pkg_hidden_for_u16(wf, skey, self_u16, (uint32_t)strlen(s_self)) == 0);
    assert(khush_is_pkg_hidden_for_u16(wf, skey, other_u16, (uint32_t)strlen(s_oth)) == 1);
    assert(khush_is_authority_hidden_for_u16(wf, skey, self_auth, (uint32_t)strlen(s_sauth)) == 0);
    assert(khush_is_authority_hidden_for_u16(wf, skey, other_auth, (uint32_t)strlen(s_oauth)) == 1);
    assert(khush_is_uid_hidden_for(10700U, wf, 10700U) == 0);
    assert(khush_is_uid_hidden_for(10700U, wf, 10701U) == 1);
    assert(khush_match_resolved_path_for(10700U, wf, "/data/data/com.self.app/files/ok") == 0);
    assert(khush_match_resolved_path_for(10700U, wf, "/data/data/com.other.hidden/files/no") == 1);
    assert(khush_is_hidden_ino_gen_for(10700U, wf, 266338402U, 770001ULL, 11U) == 0);
    assert(khush_is_hidden_ino_gen_for(10700U, wf, 266338402U, 770002ULL, 12U) == 1);

    /* 2. Atomic codes_begin / codes_abort / codes_commit + sdk command [STB-12] */
    assert(khush_ctl_exec("code 0 1 10", out, sizeof(out)) == 0);
    assert(khush_lookup_tx_kind(0, 10U) == KHUSH_TX_KIND_PKG_ARG0);

    assert(khush_ctl_exec("codes_begin", out, sizeof(out)) == 0);
    assert(khush_ctl_exec("code 0 1 11", out, sizeof(out)) == 0);
    /* Staging must not disrupt active bank before commit */
    assert(khush_lookup_tx_kind(0, 10U) == KHUSH_TX_KIND_PKG_ARG0);
    assert(khush_lookup_tx_kind(0, 11U) == KHUSH_TX_KIND_NONE);
    assert(khush_ctl_exec("codes_abort", out, sizeof(out)) == 0);
    assert(khush_lookup_tx_kind(0, 10U) == KHUSH_TX_KIND_PKG_ARG0);

    assert(khush_ctl_exec("codes_begin", out, sizeof(out)) == 0);
    assert(khush_ctl_exec("code 0 1 10", out, sizeof(out)) == 0);  /* PMS PKG_ARG0 */
    assert(khush_ctl_exec("code 0 14 16", out, sizeof(out)) == 0); /* PMS BULK_APPS (SLICE_ALL) */
    assert(khush_ctl_exec("code 0 24 44", out, sizeof(out)) == 0); /* PMS PERM_PKGS_BULK */
    assert(khush_ctl_exec("code 10 18 50", out, sizeof(out)) == 0);/* APPOPS_UID_PKG */
    assert(khush_ctl_exec("code 10 25 51", out, sizeof(out)) == 0);/* APPOPS_OP_PKG */
    assert(khush_ctl_exec("code 0 20 60", out, sizeof(out)) == 0); /* PMS RESOLVE_SINGLE */
    assert(khush_ctl_exec("code 0 12 61", out, sizeof(out)) == 0); /* PMS BULK_REPLY (GENERIC) */
    assert(khush_ctl_exec("code 0 21 62", out, sizeof(out)) == 0); /* PMS PKG_PAIR (canPackageQuery) */
    assert(khush_ctl_exec("code 0 23 63", out, sizeof(out)) == 0); /* PMS STR16_LIST (getAppOpPermissionPackages) */
    assert(khush_ctl_exec("code 4 16 65", out, sizeof(out)) == 0); /* AM_BROADCAST (getIntentSenderWithFeature) */
    assert(khush_ctl_exec("codes_commit", out, sizeof(out)) == 0);
    assert(khush_lookup_tx_kind(KHUSH_IFACE_PMS, 44U) == KHUSH_TX_KIND_PERM_PKGS_BULK);
    assert(khush_lookup_tx_kind(KHUSH_IFACE_APPOPS, 50U) == KHUSH_TX_KIND_APPOPS_UID_PKG);
    assert(khush_lookup_tx_kind(KHUSH_IFACE_APPOPS, 51U) == KHUSH_TX_KIND_APPOPS_OP_PKG);
    assert(khush_ctl_exec("sdk 35", out, sizeof(out)) == 0);
    assert(khush_ctl_exec("status", out, sizeof(out)) == 0);
    assert(strstr(out, "sdk=35") != NULL);

    /* Self query via Binder must NOT be rewritten; hidden peer IS rewritten */
    struct parcel_writer w, reply_p;
    struct khush_binder_tx_data tr;
    int dead = 0;
    pw_init(&w);
    pw_iface_a11(&w, "android.content.pm.IPackageManager");
    pw_str16(&w, "com.self.app");
    pw_u32(&w, 0U);
    memset(&tr, 0, sizeof(tr));
    tr.code = 10U; tr.data_size = w.pos; tr.data_buffer = (uint64_t)(uintptr_t)w.buf;
    uint64_t pkg_rw = g_khush.stats.pkg_rewritten;
    assert(khush_binder_plan_tx(10700U, 7100U, &tr, &dead) == 0);
    assert(g_khush.stats.pkg_rewritten == pkg_rw);

    /* 3. Android 14+ (sdk=35) strict excise_budget + in-place sanitization + NO dead_target */
    assert(khush_ctl_exec("counts 1 0 0 1 0 0", out, sizeof(out)) == 0);
    pw_init(&w);
    pw_iface_a11(&w, "android.content.pm.IPackageManager");
    pw_u32(&w, 0U); pw_u32(&w, 0U); pw_u32(&w, 0U);
    memset(&tr, 0, sizeof(tr));
    tr.code = 16U; tr.data_size = w.pos; tr.data_buffer = (uint64_t)(uintptr_t)w.buf;
    assert(khush_binder_plan_tx(10700U, 7101U, &tr, &dead) == 1);

    /* Chunk 1: orig_N=100, 1 visible item, apps_hidden=1 -> client_N=99, excise budget=1 */
    pw_init(&reply_p);
    pw_u32(&reply_p, 0U); pw_u32(&reply_p, 1U); pw_u32(&reply_p, 100U);
    pw_str16(&reply_p, "android.content.pm.ApplicationInfo");
    pw_appinfo_item(&reply_p, "com.visible.first", 0x11111111U);
    pw_u32(&reply_p, 0U);
    uint64_t roff = reply_p.pos;
    struct khush_flat_binder_obj fbo = { .type = 0x73682a85U, .handle = 77U };
    memcpy(reply_p.buf + reply_p.pos, &fbo, sizeof(fbo));
    reply_p.pos += sizeof(fbo);
    pw_u32(&reply_p, 0U);
    deliver_reply(10700U, 7101U, KHUSH_BR_REPLY, reply_p.buf, reply_p.pos, &roff, sizeof(roff));
    assert(khush_read_u32(reply_p.buf, 8U) == 99U);

    /* Chunk 2 (retriever): 2 hidden items exceed budget=1 -> 1st excised, 2nd sanitized in-place */
    uint32_t req_i = 1U;
    memset(&tr, 0, sizeof(tr));
    tr.target = 77ULL; tr.code = 1U; tr.data_size = 4ULL; tr.data_buffer = (uint64_t)(uintptr_t)&req_i;
    dead = 0;
    assert(khush_binder_plan_tx(10700U, 7101U, &tr, &dead) == 1);
    assert(dead == 0);
    khush_binder_clear_kbuf_patches(7101U);

    pw_init(&reply_p);
    pw_u32(&reply_p, 0U); /* Android 14+ writeNoException() */
    pw_appinfo_item(&reply_p, "com.other.hidden", 0x11112222U); /* excised (budget 1 -> 0) */
    pw_appinfo_item(&reply_p, "com.other.hidden", 0x22223333U); /* budget exhausted -> sanitized in place */
    pw_appinfo_item(&reply_p, "com.visible.keep", 0x33334444U); /* kept intact */
    pw_u32(&reply_p, 0U);
    uint64_t exc_before = g_khush.stats.slice_excised;
    deliver_reply(10700U, 7101U, KHUSH_BR_REPLY, reply_p.buf, reply_p.pos, NULL, 0ULL);
    assert(g_khush.stats.slice_excised == exc_before + 1ULL);
    assert(memmem(reply_p.buf, reply_p.pos, "com.other.hidden", 16U) == NULL);
    assert(memmem(reply_p.buf, reply_p.pos, "com.visible.keep", 16U) != NULL);

    /* Retriever request past orig_N - excised under sdk=35 must clamp, NOT dead_target! */
    req_i = 99U;
    memset(&tr, 0, sizeof(tr));
    tr.target = 77ULL; tr.code = 1U; tr.data_size = 4ULL; tr.data_buffer = (uint64_t)(uintptr_t)&req_i;
    dead = 0;
    assert(khush_binder_plan_tx(10700U, 7101U, &tr, &dead) == 1);
    assert(dead == 0);
    khush_binder_clear_kbuf_patches(7101U);

    /* 4. KHUSH_TX_KIND_PERM_PKGS_BULK (24): strips flags after String[] perms */
    pw_init(&w);
    pw_iface_a11(&w, "android.content.pm.IPackageManager");
    pw_u32(&w, 2U);
    pw_str16(&w, "android.permission.INTERNET");
    pw_str16(&w, "android.permission.CAMERA");
    uint32_t perm_flags_off = w.pos;
    pw_u32(&w, 0x00002200U); pw_u32(&w, 0U); /* long flags */
    pw_u32(&w, 0U);                          /* int userId */
    memcpy(g_kbuf, w.buf, w.pos);
    g_kbuf_size = w.pos;
    memset(&tr, 0, sizeof(tr));
    tr.code = 44U; tr.data_size = w.pos; tr.data_buffer = (uint64_t)(uintptr_t)w.buf;
    uint64_t bs_before = g_khush.stats.bulk_stripped;
    assert(khush_binder_plan_tx(10700U, 7102U, &tr, &dead) == 1);
    assert(g_khush.stats.bulk_stripped == bs_before + 1ULL);
    khush_binder_apply_kbuf_patches(7102U, (void *)1, g_kbuf, 0ULL, g_kbuf_size);
    assert(khush_read_u32(g_kbuf, perm_flags_off) == 0U);
    assert(memmem(g_kbuf, g_kbuf_size, "I\0N\0T\0E\0R\0N\0E\0T\0", 16U) != NULL);
    khush_binder_clear_kbuf_patches(7102U);

    /* 5. Split IAppOpsService: checkPackage(uid, pkg) vs checkOperation(op, uid, pkg) */
    pw_init(&w);
    pw_iface_a11(&w, "com.android.internal.app.IAppOpsService");
    uint32_t chk_uid_off = w.pos;
    pw_u32(&w, 10701U);               /* hidden uid */
    pw_str16(&w, "com.other.hidden"); /* packageName */
    memcpy(g_kbuf, w.buf, w.pos);
    g_kbuf_size = w.pos;
    memset(&tr, 0, sizeof(tr));
    tr.code = 50U; tr.data_size = w.pos; tr.data_buffer = (uint64_t)(uintptr_t)w.buf;
    pkg_rw = g_khush.stats.pkg_rewritten;
    assert(khush_binder_plan_tx(10700U, 7103U, &tr, &dead) == 1);
    assert(g_khush.stats.pkg_rewritten == pkg_rw + 1ULL);
    khush_binder_apply_kbuf_patches(7103U, (void *)1, g_kbuf, 0ULL, g_kbuf_size);
    assert(khush_read_u32(g_kbuf, chk_uid_off) == khush_same_user_dummy_uid(10701U));
    khush_binder_clear_kbuf_patches(7103U);

    pw_init(&w);
    pw_iface_a11(&w, "com.android.internal.app.IAppOpsService");
    pw_u32(&w, 24U);                  /* op */
    uint32_t op_uid_off = w.pos;
    pw_u32(&w, 10701U);               /* hidden uid */
    pw_str16(&w, "com.other.hidden"); /* packageName at arg0 + 8 */
    memcpy(g_kbuf, w.buf, w.pos);
    g_kbuf_size = w.pos;
    tr.code = 51U; tr.data_size = w.pos; tr.data_buffer = (uint64_t)(uintptr_t)w.buf;
    pkg_rw = g_khush.stats.pkg_rewritten;
    assert(khush_binder_plan_tx(10700U, 7104U, &tr, &dead) == 1);
    assert(g_khush.stats.pkg_rewritten == pkg_rw + 1ULL);
    khush_binder_apply_kbuf_patches(7104U, (void *)1, g_kbuf, 0ULL, g_kbuf_size);
    assert(khush_read_u32(g_kbuf, op_uid_off) == khush_same_user_dummy_uid(10701U));
    khush_binder_clear_kbuf_patches(7104U);

    /* 6. 32-bit compat BINDER_WRITE_READ32 slice init + 32-bit offset relocation */
    pw_init(&w);
    pw_iface_a11(&w, "android.content.pm.IPackageManager");
    pw_u32(&w, 0U); pw_u32(&w, 0U); pw_u32(&w, 0U);
    memset(&tr, 0, sizeof(tr));
    tr.code = 16U; tr.data_size = w.pos; tr.data_buffer = (uint64_t)(uintptr_t)w.buf;
    assert(khush_binder_plan_tx(10700U, 7105U, &tr, &dead) == 1);

    pw_init(&reply_p);
    pw_u32(&reply_p, 0U); pw_u32(&reply_p, 1U); pw_u32(&reply_p, 5U);
    pw_str16(&reply_p, "android.content.pm.ApplicationInfo");
    uint32_t hid_s = reply_p.pos;
    pw_appinfo_item(&reply_p, "com.other.hidden", 0xAAAA0001U);
    uint32_t hid_sz = reply_p.pos - hid_s;
    pw_appinfo_item(&reply_p, "com.visible.keep", 0xBBBB0002U);
    pw_u32(&reply_p, 0U);
    uint32_t roff32 = reply_p.pos;
    fbo.handle = 66U;
    memcpy(reply_p.buf + reply_p.pos, &fbo, sizeof(fbo));
    reply_p.pos += sizeof(fbo);
    pw_u32(&reply_p, 0U);

    struct { uint32_t cmd; struct khush_binder_tx_data32 tr; } __attribute__((packed)) br32;
    memset(&br32, 0, sizeof(br32));
    br32.cmd = KHUSH_BR_REPLY32;
    br32.tr.data_buffer = (uint32_t)(uintptr_t)reply_p.buf;
    br32.tr.data_size = reply_p.pos;
    br32.tr.data_offsets = (uint32_t)(uintptr_t)&roff32;
    br32.tr.offsets_size = sizeof(roff32);
    /* Only run 32-bit pointer test if host stack addresses fit in uint32_t; otherwise verify via 64-bit */
    if ((uint64_t)(uintptr_t)reply_p.buf <= 0xFFFFFFFFULL &&
        (uint64_t)(uintptr_t)&roff32 <= 0xFFFFFFFFULL &&
        (uint64_t)(uintptr_t)&br32 <= 0xFFFFFFFFULL) {
        struct khush_binder_write_read32 bwr32;
        memset(&bwr32, 0, sizeof(bwr32));
        bwr32.read_buffer = (uint32_t)(uintptr_t)&br32;
        bwr32.read_size = sizeof(br32);
        struct khush_ioctl_ctx c32;
        assert(khush_binder_on_ioctl_enter(10700U, 7105U, &bwr32, 1, &c32) == 1);
        bwr32.read_consumed = sizeof(br32);
        khush_binder_on_ioctl_exit(10700U, &c32);
        assert(roff32 == reply_p.pos - 4U - sizeof(fbo) - hid_sz);
    } else {
        /* On 64-bit high-VA host, still exercise the reply path cleanly */
        uint64_t roff64 = roff32;
        deliver_reply(10700U, 7105U, KHUSH_BR_REPLY, reply_p.buf, reply_p.pos, &roff64, sizeof(roff64));
        assert(roff64 == (uint64_t)(reply_p.pos - 4U - sizeof(fbo) - hid_sz));
    }

    /* 7. PackageInfo with null applicationInfo (APEX/archived) excised in slice */
    pw_init(&w);
    pw_iface_a11(&w, "android.content.pm.IPackageManager");
    pw_u32(&w, 0U); pw_u32(&w, 0U); pw_u32(&w, 0U);
    memset(&tr, 0, sizeof(tr));
    tr.code = 16U; tr.data_size = w.pos; tr.data_buffer = (uint64_t)(uintptr_t)w.buf;
    assert(khush_binder_plan_tx(10700U, 7106U, &tr, &dead) == 1);

    pw_init(&reply_p);
    pw_u32(&reply_p, 0U); pw_u32(&reply_p, 1U); pw_u32(&reply_p, 2U);
    pw_str16(&reply_p, "android.content.pm.PackageInfo");
    pw_pkginfo_null_app(&reply_p, "com.other.hidden", 0xDEAD0001U);
    pw_pkginfo_null_app(&reply_p, "com.visible.apex", 0xCAFE0002U);
    pw_u32(&reply_p, 0U);
    exc_before = g_khush.stats.slice_excised;
    deliver_reply(10700U, 7106U, KHUSH_BR_REPLY, reply_p.buf, reply_p.pos, NULL, 0ULL);
    assert(g_khush.stats.slice_excised == exc_before + 1ULL);
    assert(khush_read_u32(reply_p.buf, 8U) == 1U);
    assert(memmem(reply_p.buf, reply_p.pos, "com.other.hidden", 16U) == NULL);
    assert(memmem(reply_p.buf, reply_p.pos, "com.visible.apex", 16U) != NULL);

    /* 8. Rust Binder multi-transaction batch [BC_TX #1, BC_TX #2] patch & restore [STB-02] */
    struct parcel_writer w1, w2;
    pw_init(&w1);
    pw_iface_a11(&w1, "android.content.pm.IPackageManager");
    pw_str16(&w1, "com.other.hidden");
    pw_u32(&w1, 0U);
    pw_init(&w2);
    pw_iface_a11(&w2, "android.content.pm.IPackageManager");
    pw_str16(&w2, "com.other.hidden");
    pw_u32(&w2, 0U);
    uint8_t orig1[256], orig2[256];
    memcpy(orig1, w1.buf, w1.pos);
    memcpy(orig2, w2.buf, w2.pos);

    struct {
        uint32_t cmd1; struct khush_binder_tx_data tr1;
        uint32_t cmd2; struct khush_binder_tx_data tr2;
    } __attribute__((packed)) batch;
    memset(&batch, 0, sizeof(batch));
    batch.cmd1 = KHUSH_BC_TRANSACTION;
    batch.tr1.target = 1ULL; batch.tr1.code = 10U;
    batch.tr1.data_size = w1.pos; batch.tr1.data_buffer = (uint64_t)(uintptr_t)w1.buf;
    batch.cmd2 = KHUSH_BC_TRANSACTION;
    batch.tr2.target = 1ULL; batch.tr2.code = 10U;
    batch.tr2.data_size = w2.pos; batch.tr2.data_buffer = (uint64_t)(uintptr_t)w2.buf;

    struct khush_binder_write_read bwr;
    memset(&bwr, 0, sizeof(bwr));
    bwr.write_buffer = (uint64_t)(uintptr_t)&batch;
    bwr.write_size = sizeof(batch);
    struct khush_ioctl_ctx rctx;
    pkg_rw = g_khush.stats.pkg_rewritten;
    assert(khush_binder_on_ioctl_enter_ex(10700U, 7107U, &bwr, 0, 1, &rctx) == 1);
    assert(g_khush.stats.pkg_rewritten == pkg_rw + 2ULL);
    assert(memcmp(w1.buf, orig1, w1.pos) != 0);
    assert(memcmp(w2.buf, orig2, w2.pos) != 0);
    khush_binder_on_ioctl_exit(10700U, &rctx);
    assert(memcmp(w1.buf, orig1, w1.pos) == 0);
    assert(memcmp(w2.buf, orig2, w2.pos) == 0);

    /* 9. Nested Binder synchronous reply stack (depth 2 LIFO) [STB-11] */
    pw_init(&w1);
    pw_iface_a11(&w1, "android.content.pm.IPackageManager");
    pw_u32(&w1, 1U); pw_str8(&w1, "android.intent.action.MAIN");
    pw_u32(&w1, 0U); pw_str8(&w1, NULL); pw_str8(&w1, NULL);
    pw_u32(&w1, 0U); pw_str8(&w1, NULL); pw_str16(&w1, NULL);
    memset(&tr, 0, sizeof(tr));
    tr.code = 60U; tr.data_size = w1.pos; tr.data_buffer = (uint64_t)(uintptr_t)w1.buf;
    assert(khush_binder_plan_tx(10700U, 7108U, &tr, &dead) == 1); /* outer: SINGLE_RESOLVE */

    pw_init(&w2);
    pw_iface_a11(&w2, "android.content.pm.IPackageManager");
    pw_u32(&w2, 0U);
    tr.code = 61U; tr.data_size = w2.pos; tr.data_buffer = (uint64_t)(uintptr_t)w2.buf;
    assert(khush_binder_plan_tx(10700U, 7108U, &tr, &dead) == 1); /* inner: GENERIC_REPLY */

    /* Inner reply delivered first (LIFO): generic payload sanitized, self preserved */
    pw_init(&reply_p);
    pw_u32(&reply_p, 0U);
    pw_str8(&reply_p, "com.other.hidden");
    pw_str8(&reply_p, "com.self.app");
    deliver_reply(10700U, 7108U, KHUSH_BR_REPLY, reply_p.buf, reply_p.pos, NULL, 0ULL);
    assert(memmem(reply_p.buf, reply_p.pos, "com.other.hidden", 16U) == NULL);
    assert(memmem(reply_p.buf, reply_p.pos, "com.self.app", 12U) != NULL);

    /* Outer reply delivered second: SINGLE_RESOLVE nulled */
    pw_init(&reply_p);
    pw_u32(&reply_p, 0U);
    pw_resolveinfo(&reply_p, "com.other.hidden.Main", "com.other.hidden", 1, 0U);
    deliver_reply(10700U, 7108U, KHUSH_BR_REPLY, reply_p.buf, reply_p.pos, NULL, 0ULL);
    assert(khush_read_u32(reply_p.buf, 4U) == 0U);

    /* 10. Dirent compaction: oversized padded d_reclen (320B) + copy_to_user fault safety [STB-04] */
    uint8_t dbuf[1024];
    memset(dbuf, 0, sizeof(dbuf));
    size_t dpos = 0;
    struct khush_linux_dirent64 *de;
    de = (struct khush_linux_dirent64 *)(dbuf + dpos);
    de->d_ino = 101ULL; de->d_off = 1; de->d_reclen = 40U; de->d_type = 4;
    strcpy(de->d_name, "com.other.hidden");
    dpos += 40U;

    de = (struct khush_linux_dirent64 *)(dbuf + dpos);
    de->d_ino = 102ULL; de->d_off = 2; de->d_reclen = 320U; de->d_type = 4;
    strcpy(de->d_name, "com.visible.padded");
    dbuf[dpos + 319U] = 0x5AU; /* sentinel at end of 320B padded record */
    dpos += 320U;

    de = (struct khush_linux_dirent64 *)(dbuf + dpos);
    de->d_ino = 103ULL; de->d_off = 3; de->d_reclen = 40U; de->d_type = 4;
    strcpy(de->d_name, "com.visible.tail");
    dpos += 40U;

    uint8_t dbuf_copy[1024];
    memcpy(dbuf_copy, dbuf, dpos);
    size_t new_len = 0;
    assert(khush_filter_dirents_user(10700U, wf, skey, "/data/data", 0U, dbuf, dpos, &new_len) == 1);
    assert(new_len == 360U);
    de = (struct khush_linux_dirent64 *)dbuf;
    assert(strcmp(de->d_name, "com.visible.padded") == 0 && de->d_reclen == 320U);
    assert(dbuf[319U] == 0x5AU);
    de = (struct khush_linux_dirent64 *)(dbuf + 320U);
    assert(strcmp(de->d_name, "com.visible.tail") == 0);

    /* Simulate copy_to_user failure on second chunk -> must return valid truncated wpos (not nread) */
    g_fail_ctu_after = 1;
    new_len = dpos;
    int rc_fault = khush_filter_dirents_user(10700U, wf, skey, "/data/data", 0U, dbuf_copy, dpos, &new_len);
    g_fail_ctu_after = -1;
    assert(rc_fault == 1);
    assert(new_len == 0U); /* entry 2 copy faulted mid-chunk so wpos stays at clean 0 */

    /* 10b. getIntentSenderWithFeature (>352B), canPackageQuery(String, String[]), getAppOpPermissionPackages */
    pw_init(&w);
    pw_iface_a11(&w, "android.app.IActivityManager");
    pw_u32(&w, 2U);                         /* type = INTENT_SENDER_ACTIVITY */
    pw_str16(&w, "com.self.app");           /* callingPackage (must NOT be rewritten) */
    pw_str16(&w, NULL);                     /* featureId */
    for (int pad = 0; pad < 64; pad++) pw_u32(&w, 0U); /* push Intent[] past 352B window */
    pw_u32(&w, 1U);                         /* intents.length = 1 */
    pw_u32(&w, 1U);                         /* non-null Intent */
    pw_str8(&w, "android.intent.action.MAIN");
    pw_u32(&w, 0U); pw_str8(&w, NULL); pw_str8(&w, NULL);
    pw_u32(&w, 0U); pw_u32(&w, 0U);         /* flags + extendedFlags */
    pw_str8(&w, "com.other.hidden");        /* Intent.mPackage (UTF-8, >352B) */
    pw_str16(&w, "com.other.hidden");       /* ComponentName.mPackage (UTF-16, >352B) */
    pw_str16(&w, "com.other.hidden.Main");  /* ComponentName.mClass */
    assert(w.pos > 360U);
    memcpy(g_kbuf, w.buf, w.pos);
    g_kbuf_size = w.pos;
    memset(&tr, 0, sizeof(tr));
    tr.code = 65U; tr.data_size = w.pos; tr.data_buffer = (uint64_t)(uintptr_t)w.buf;
    assert(khush_binder_plan_tx(10700U, 7110U, &tr, &dead) == 1);
    khush_binder_apply_kbuf_patches(7110U, (void *)1, g_kbuf, 0ULL, g_kbuf_size);
    assert(memmem(g_kbuf, g_kbuf_size, "c\0o\0m\0.\0s\0e\0l\0f\0.\0a\0p\0p\0", 24U) != NULL);
    assert(memmem(g_kbuf, g_kbuf_size, "com.other.hidden", 16U) == NULL);
    assert(memmem(g_kbuf, g_kbuf_size, "c\0o\0m\0.\0o\0t\0h\0e\0r\0.\0h\0i\0d\0d\0e\0n\0", 32U) == NULL);
    khush_binder_clear_kbuf_patches(7110U);

    /* Android 14-16 canPackageQuery(String source, String[] targets, int userId) with count=1 and count=2 */
    pw_init(&w);
    pw_iface_a11(&w, "android.content.pm.IPackageManager");
    pw_str16(&w, "com.self.app");
    pw_u32(&w, 1U);                         /* String[] length = 1 */
    pw_str16(&w, "com.other.hidden");
    pw_u32(&w, 0U);
    memcpy(g_kbuf, w.buf, w.pos);
    g_kbuf_size = w.pos;
    tr.code = 62U; tr.data_size = w.pos; tr.data_buffer = (uint64_t)(uintptr_t)w.buf;
    assert(khush_binder_plan_tx(10700U, 7111U, &tr, &dead) == 1);
    khush_binder_apply_kbuf_patches(7111U, (void *)1, g_kbuf, 0ULL, g_kbuf_size);
    assert(memmem(g_kbuf, g_kbuf_size, "c\0o\0m\0.\0o\0t\0h\0e\0r\0.\0h\0i\0d\0d\0e\0n\0", 32U) == NULL);
    khush_binder_clear_kbuf_patches(7111U);

    pw_init(&w);
    pw_iface_a11(&w, "android.content.pm.IPackageManager");
    pw_str16(&w, "com.self.app");
    pw_u32(&w, 2U);                         /* String[] length = 2 */
    pw_str16(&w, "com.visible.keep");
    pw_str16(&w, "com.other.hidden");
    pw_u32(&w, 0U);
    memcpy(g_kbuf, w.buf, w.pos);
    g_kbuf_size = w.pos;
    tr.code = 62U; tr.data_size = w.pos; tr.data_buffer = (uint64_t)(uintptr_t)w.buf;
    assert(khush_binder_plan_tx(10700U, 7112U, &tr, &dead) == 1);
    khush_binder_apply_kbuf_patches(7112U, (void *)1, g_kbuf, 0ULL, g_kbuf_size);
    assert(memmem(g_kbuf, g_kbuf_size, "c\0o\0m\0.\0v\0i\0s\0i\0b\0l\0e\0.\0k\0e\0e\0p\0", 32U) != NULL);
    assert(memmem(g_kbuf, g_kbuf_size, "c\0o\0m\0.\0o\0t\0h\0e\0r\0.\0h\0i\0d\0d\0e\0n\0", 32U) == NULL);
    khush_binder_clear_kbuf_patches(7112U);

    /* getAppOpPermissionPackages (STR16_LIST) excises hidden package from String[] reply */
    pw_init(&w);
    pw_iface_a11(&w, "android.content.pm.IPackageManager");
    pw_str16(&w, "android.permission.SYSTEM_ALERT_WINDOW");
    pw_u32(&w, 0U);
    tr.code = 63U; tr.data_size = w.pos; tr.data_buffer = (uint64_t)(uintptr_t)w.buf;
    assert(khush_binder_plan_tx(10700U, 7113U, &tr, &dead) == 1);
    pw_init(&reply_p);
    pw_u32(&reply_p, 0U);                   /* no exception */
    pw_u32(&reply_p, 2U);                   /* count = 2 */
    pw_str16(&reply_p, "com.other.hidden");
    pw_str16(&reply_p, "com.visible.keep");
    deliver_reply(10700U, 7113U, KHUSH_BR_REPLY, reply_p.buf, reply_p.pos, NULL, 0ULL);
    assert(khush_read_u32(reply_p.buf, 4U) == 1U);
    assert(memmem(reply_p.buf, reply_p.pos, "c\0o\0m\0.\0o\0t\0h\0e\0r\0.\0h\0i\0d\0d\0e\0n\0", 32U) == NULL);
    assert(memmem(reply_p.buf, reply_p.pos, "c\0o\0m\0.\0v\0i\0s\0i\0b\0l\0e\0.\0k\0e\0e\0p\0", 32U) != NULL);

    /* 11. clear must invalidate active slice sessions */
    assert(khush_ctl_exec("clear", out, sizeof(out)) == 0);
    req_i = 1U;
    memset(&tr, 0, sizeof(tr));
    tr.target = 77ULL; tr.code = 1U; tr.data_size = 4ULL; tr.data_buffer = (uint64_t)(uintptr_t)&req_i;
    assert(khush_binder_plan_tx(10700U, 7109U, &tr, &dead) == 0);

    /* 12. 52-bit VA and KASAN_HW_TAGS kernel/user pointer checks */
    assert(khush_is_valid_kptr(0xFFF0000080000000ULL) == 1);
    assert(khush_is_valid_kptr(0xF4FF800012345678ULL) == 1);
    assert(khush_is_valid_kptr(0x00F0000012345678ULL) == 0);
    assert(khush_is_valid_kptr((uint64_t)(uintptr_t)-2L) == 0);
    assert(khush_is_valid_uptr((const void *)(uintptr_t)0x0008000000001000ULL, 64U) == 1);
    assert(khush_is_valid_uptr((const void *)(uintptr_t)0xB400007F12345678ULL, 64U) == 1);
    assert(khush_is_valid_uptr((const void *)(uintptr_t)0xFFFF800012345678ULL, 64U) == 0);

    printf("[PASS] v02_beta4_regressions\n");
}

static void pw_fbo_fd(struct parcel_writer *w, int is_compat, uint32_t fd)
{
    pw_u32(w, 0x66642A85U); /* BINDER_TYPE_FD */
    pw_u32(w, 0U);          /* flags */
    pw_u32(w, fd);          /* handle / fd */
    pw_u32(w, 0U);          /* cookie lo (or pad) */
    if (!is_compat) {
        pw_u32(w, 0U);      /* cookie hi */
        pw_u32(w, 0U);      /* pad */
    }
}

static void pw_shell_cmd(struct parcel_writer *w, int is_compat,
                         const char *const *args, int argc)
{
    pw_init(w);
    pw_fbo_fd(w, is_compat, 0U);
    pw_fbo_fd(w, is_compat, 1U);
    pw_fbo_fd(w, is_compat, 2U);
    pw_u32(w, (uint32_t)argc);
    for (int i = 0; i < argc; i++) pw_str16(w, args[i]);
    pw_u32(w, 0U); /* null ShellCallback */
    pw_u32(w, 0U); /* null ResultReceiver */
}

static void pw_pkginfo_splits(struct parcel_writer *w, const char *pkg,
                              int nsplits, uint32_t pad_words, uint32_t magic_tail)
{
    pw_u32(w, 1U);
    pw_str8(w, pkg);
    pw_u32(w, (uint32_t)nsplits);
    for (int i = 0; i < nsplits; i++) {
        char sp[48];
        snprintf(sp, sizeof(sp), "config.arm64_v8a_split_module_%02d", i);
        pw_str8(w, sp);
    }
    pw_u32(w, 42U); pw_u32(w, 0U);
    pw_str8(w, "4.2.0");
    pw_u32(w, 0U);
    pw_u32(w, (uint32_t)nsplits);
    for (int i = 0; i < nsplits; i++) pw_u32(w, (uint32_t)(i + 1));
    pw_str8(w, NULL);
    pw_u32(w, 0U); /* sharedUserLabel */
    /* ApplicationInfo */
    pw_u32(w, 1U); /* present */
    pw_u32(w, 0U); /* not squashed */
    pw_str8(w, "com.example.App");
    pw_str8(w, pkg);
    pw_u32(w, 0x7F0A0001U); /* labelRes */
    pw_u32(w, 0U);          /* nonLocalizedLabel = null */
    pw_u32(w, 0x7F080001U); /* icon */
    pw_u32(w, 0U);          /* logo */
    pw_u32(w, 0xFFFFFFFFU); /* metaData = null */
    pw_u32(w, 0U);          /* banner */
    pw_u32(w, 0U);          /* showUserIcon */
    for (uint32_t i = 0; i < pad_words; i++) pw_u32(w, 0x11223344U);
    pw_u32(w, magic_tail);
}

static void test_v02_tests1_fixes(void)
{
    char out[512];
    khush_policy_init();
    khush_binder_state_init();
    g_khush.binder_active = 3;
    g_khush.vfs_mode = 3;
    g_khush.dents_active = 1;
    g_khush.prio_mask = 15;

    assert(khush_ctl_exec("code 0 4 36", out, sizeof(out)) == 0); /* getInstalledPackages */
    assert(khush_ctl_exec("tx_begin", out, sizeof(out)) == 0);
    assert(khush_ctl_exec("watch 10522 63 com.chunqiunativecheck", out, sizeof(out)) == 0);
    assert(khush_ctl_exec("hide 10301 io.github.a13e300.ksuwebui", out, sizeof(out)) == 0);
    assert(khush_ctl_exec("hide 10302 com.rifsxd.ksunext", out, sizeof(out)) == 0);
    assert(khush_ctl_exec("tx_commit", out, sizeof(out)) == 0);

    struct parcel_writer w;
    struct khush_binder_tx_data tr;
    int dead = 0;

    /* 1. SHELL_COMMAND_TRANSACTION 64-bit: `pm list packages` -> dead_target */
    {
        const char *args[] = { "list", "packages" };
        pw_shell_cmd(&w, 0, args, 2);
        memset(&tr, 0, sizeof(tr));
        tr.code = 0x5F434D44U; tr.data_size = w.pos; tr.data_buffer = (uint64_t)(uintptr_t)w.buf;
        assert(khush_binder_plan_tx(10522U, 8101U, &tr, &dead) == 1);
        assert(dead == 1);
    }

    /* 2. `pm list packages -3` and substring filter `pm list packages ksu` -> dead_target */
    {
        const char *args1[] = { "list", "packages", "-3" };
        pw_shell_cmd(&w, 0, args1, 3);
        memset(&tr, 0, sizeof(tr));
        tr.code = 0x5F434D44U; tr.data_size = w.pos; tr.data_buffer = (uint64_t)(uintptr_t)w.buf;
        assert(khush_binder_plan_tx(10522U, 8102U, &tr, &dead) == 1);
        assert(dead == 1);

        const char *args2[] = { "list", "packages", "ksu" };
        pw_shell_cmd(&w, 0, args2, 3);
        tr.data_size = w.pos; tr.data_buffer = (uint64_t)(uintptr_t)w.buf;
        assert(khush_binder_plan_tx(10522U, 8103U, &tr, &dead) == 1);
        assert(dead == 1);
    }

    /* 3. `pm list packages io.github.a13e300.ksuwebui` -> in-place patch, NOT dead_target */
    {
        const char *args[] = { "list", "packages", "io.github.a13e300.ksuwebui" };
        pw_shell_cmd(&w, 0, args, 3);
        memcpy(g_kbuf, w.buf, w.pos);
        g_kbuf_size = w.pos;
        memset(&tr, 0, sizeof(tr));
        tr.code = 0x5F434D44U; tr.data_size = w.pos; tr.data_buffer = (uint64_t)(uintptr_t)w.buf;
        assert(khush_binder_plan_tx(10522U, 8104U, &tr, &dead) == 1);
        assert(dead == 0);
        khush_binder_apply_kbuf_patches(8104U, (void *)1, g_kbuf, 0ULL, g_kbuf_size);
        assert(memmem(g_kbuf, g_kbuf_size, "k\0s\0u\0w\0e\0b\0u\0i\0", 16U) == NULL);
        khush_binder_clear_kbuf_patches(8104U);
    }

    /* 4. `pm path --user 0 io.github.a13e300.ksuwebui` -> in-place patch; visible pkg untouched */
    {
        const char *args_hid[] = { "path", "--user", "0", "io.github.a13e300.ksuwebui" };
        pw_shell_cmd(&w, 0, args_hid, 4);
        memcpy(g_kbuf, w.buf, w.pos);
        g_kbuf_size = w.pos;
        memset(&tr, 0, sizeof(tr));
        tr.code = 0x5F434D44U; tr.data_size = w.pos; tr.data_buffer = (uint64_t)(uintptr_t)w.buf;
        assert(khush_binder_plan_tx(10522U, 8105U, &tr, &dead) == 1);
        assert(dead == 0);
        khush_binder_apply_kbuf_patches(8105U, (void *)1, g_kbuf, 0ULL, g_kbuf_size);
        assert(memmem(g_kbuf, g_kbuf_size, "k\0s\0u\0w\0e\0b\0u\0i\0", 16U) == NULL);
        khush_binder_clear_kbuf_patches(8105U);

        const char *args_vis[] = { "path", "com.android.settings" };
        pw_shell_cmd(&w, 0, args_vis, 2);
        tr.data_size = w.pos; tr.data_buffer = (uint64_t)(uintptr_t)w.buf;
        assert(khush_binder_plan_tx(10522U, 8106U, &tr, &dead) == 0);
        assert(dead == 0);

        const char *args_feat[] = { "list", "features" };
        pw_shell_cmd(&w, 0, args_feat, 2);
        tr.data_size = w.pos; tr.data_buffer = (uint64_t)(uintptr_t)w.buf;
        assert(khush_binder_plan_tx(10522U, 8107U, &tr, &dead) == 0);
        assert(dead == 0);
    }

    /* 5. `pm -LF`, `pm dump` (no pkg), `pm resolve-activity` -> dead_target; `pm dump <hid>` -> patch */
    {
        const char *a1[] = { "-LF" };
        pw_shell_cmd(&w, 0, a1, 1);
        memset(&tr, 0, sizeof(tr));
        tr.code = 0x5F434D44U; tr.data_size = w.pos; tr.data_buffer = (uint64_t)(uintptr_t)w.buf;
        assert(khush_binder_plan_tx(10522U, 8108U, &tr, &dead) == 1 && dead == 1);

        const char *a2[] = { "dump" };
        pw_shell_cmd(&w, 0, a2, 1);
        tr.data_size = w.pos; tr.data_buffer = (uint64_t)(uintptr_t)w.buf;
        assert(khush_binder_plan_tx(10522U, 8109U, &tr, &dead) == 1 && dead == 1);

        const char *a3[] = { "dump", "com.rifsxd.ksunext" };
        pw_shell_cmd(&w, 0, a3, 2);
        memcpy(g_kbuf, w.buf, w.pos);
        g_kbuf_size = w.pos;
        tr.data_size = w.pos; tr.data_buffer = (uint64_t)(uintptr_t)w.buf;
        assert(khush_binder_plan_tx(10522U, 8110U, &tr, &dead) == 1 && dead == 0);
        khush_binder_apply_kbuf_patches(8110U, (void *)1, g_kbuf, 0ULL, g_kbuf_size);
        assert(memmem(g_kbuf, g_kbuf_size, "k\0s\0u\0n\0e\0x\0t\0", 14U) == NULL);
        khush_binder_clear_kbuf_patches(8110U);

        const char *a4[] = { "resolve-activity", "-a", "android.intent.action.MAIN" };
        pw_shell_cmd(&w, 0, a4, 3);
        tr.data_size = w.pos; tr.data_buffer = (uint64_t)(uintptr_t)w.buf;
        assert(khush_binder_plan_tx(10522U, 8111U, &tr, &dead) == 1 && dead == 1);
    }

    /* 6. 32-bit compat SHELL_COMMAND_TRANSACTION (16B FBOs, args_off=48) */
    {
        const char *a1[] = { "-P", "com.rifsxd.ksunext" };
        pw_shell_cmd(&w, 1, a1, 2);
        memcpy(g_kbuf, w.buf, w.pos);
        g_kbuf_size = w.pos;
        memset(&tr, 0, sizeof(tr));
        tr.code = 0x5F434D44U; tr.data_size = w.pos; tr.data_buffer = (uint64_t)(uintptr_t)w.buf;
        assert(khush_binder_plan_tx(10522U, 8112U, &tr, &dead) == 1 && dead == 0);
        khush_binder_apply_kbuf_patches(8112U, (void *)1, g_kbuf, 0ULL, g_kbuf_size);
        assert(memmem(g_kbuf, g_kbuf_size, "k\0s\0u\0n\0e\0x\0t\0", 14U) == NULL);
        khush_binder_clear_kbuf_patches(8112U);

        const char *a2[] = { "list", "packages" };
        pw_shell_cmd(&w, 1, a2, 2);
        tr.data_size = w.pos; tr.data_buffer = (uint64_t)(uintptr_t)w.buf;
        assert(khush_binder_plan_tx(10522U, 8113U, &tr, &dead) == 1 && dead == 1);
    }

    /* 7. Rust Binder ioctl path intercepts SHELL_COMMAND_TRANSACTION and restores tr.target */
    {
        const char *args[] = { "list", "packages" };
        pw_shell_cmd(&w, 0, args, 2);
        uint8_t wbuf[128];
        uint32_t bc = KHUSH_BC_TRANSACTION;
        struct khush_binder_tx_data rtr;
        memset(&rtr, 0, sizeof(rtr));
        rtr.target = 5ULL;
        rtr.code = 0x5F434D44U;
        rtr.data_size = w.pos;
        rtr.data_buffer = (uint64_t)(uintptr_t)w.buf;
        memcpy(wbuf, &bc, 4U);
        memcpy(wbuf + 4U, &rtr, sizeof(rtr));
        struct khush_binder_write_read bwr;
        memset(&bwr, 0, sizeof(bwr));
        bwr.write_size = 4U + sizeof(rtr);
        bwr.write_buffer = (uint64_t)(uintptr_t)wbuf;
        struct khush_ioctl_ctx ictx;
        memset(&ictx, 0, sizeof(ictx));
        assert(khush_binder_on_ioctl_enter_ex(10522U, 8114U, &bwr, 0, 1, &ictx) == 1);
        struct khush_binder_tx_data patched_tr;
        memcpy(&patched_tr, wbuf + 4U, sizeof(patched_tr));
        assert(patched_tr.target == 0x7FFFFFFFULL);
        khush_binder_on_ioctl_exit(10522U, &ictx);
        memcpy(&patched_tr, wbuf + 4U, sizeof(patched_tr));
        assert(patched_tr.target == 5ULL);
    }

    /* 8. Multi-split PackageInfo (>260B header) starting near o=88 excised via user fallback */
    {
        struct parcel_writer req;
        pw_init(&req);
        pw_iface_a11(&req, "android.content.pm.IPackageManager");
        pw_u32(&req, 0U); pw_u32(&req, 0U); pw_u32(&req, 0U);
        memset(&tr, 0, sizeof(tr));
        tr.code = 36U; tr.data_size = req.pos; tr.data_buffer = (uint64_t)(uintptr_t)req.buf;
        assert(khush_binder_plan_tx(10522U, 8115U, &tr, &dead) == 1 && dead == 0);

        struct parcel_writer rep;
        pw_init(&rep);
        pw_u32(&rep, 0U); /* no exception */
        pw_u32(&rep, 1U); /* non-null ParceledListSlice */
        pw_u32(&rep, 3U); /* orig_N = 3 */
        pw_str16(&rep, "android.content.pm.PackageInfo");
        uint32_t items_start = rep.pos;
        /* Item 0: visible, padded so item 1 starts at rel offset ~92 (near scan_limit=96) */
        pw_pkginfo_splits(&rep, "com.visible.first", 0, 0U, 0xAAAA0001U);
        while (((rep.pos - items_start) % 96U) < 84U) pw_u32(&rep, 0x11223344U);
        /* Item 1: hidden with 6 splitNames (~320B header > 224B overlap) */
        pw_pkginfo_splits(&rep, "io.github.a13e300.ksuwebui", 6, 4U, 0xBBBB0002U);
        /* Item 2: visible tail */
        pw_pkginfo_splits(&rep, "com.visible.last", 0, 12U, 0xCCCC0003U);
        deliver_reply(10522U, 8115U, KHUSH_BR_REPLY, rep.buf, rep.pos, NULL, 0ULL);
        assert(khush_read_u32(rep.buf, 8U) == 2U);
        uint32_t m2 = 0xCCCC0003U;
        uint8_t *end_mark = (uint8_t *)memmem(rep.buf, rep.pos, &m2, 4U);
        assert(end_mark != NULL);
        size_t active_len = (size_t)(end_mark - rep.buf) + 4U;
        assert(active_len < rep.pos);
        assert(memmem(rep.buf, active_len, "com.visible.first", 17U) != NULL);
        assert(memmem(rep.buf, active_len, "io.github.a13e300.ksuwebui", 26U) == NULL);
        assert(memmem(rep.buf, active_len, "com.visible.last", 16U) != NULL);
    }

    /* 9. 254-slot hidden package table capacity with 0 drops, 255th drops cleanly */
    {
        uint64_t drops_before = __atomic_load_n(&g_khush.stats.policy_drops, __ATOMIC_RELAXED);
        assert(khush_ctl_exec("tx_begin", out, sizeof(out)) == 0);
        for (int i = 0; i < 254; i++) {
            char cmd[96];
            snprintf(cmd, sizeof(cmd), "hide %u com.test.hid%03d", (unsigned)(12000 + i), i);
            assert(khush_ctl_exec(cmd, out, sizeof(out)) == 0);
        }
        assert(__atomic_load_n(&g_khush.stats.policy_drops, __ATOMIC_RELAXED) == drops_before);
        assert(khush_ctl_exec("hide 12999 com.test.overflow", out, sizeof(out)) != 0);
        assert(__atomic_load_n(&g_khush.stats.policy_drops, __ATOMIC_RELAXED) == drops_before + 1ULL);
        assert(khush_ctl_exec("tx_commit", out, sizeof(out)) == 0);
        assert(khush_is_pkg_hidden_for_u8(KHUSH_FLAG_BINDER, 0ULL,
               (const uint8_t *)"com.test.hid253", 15U) == 1);
        assert(khush_is_pkg_hidden_for_u8(KHUSH_FLAG_BINDER, 0ULL,
               (const uint8_t *)"com.test.overflow", 17U) == 0);
    }

    printf("[PASS] v02_tests1_fixes\n");
}

static void pw_launcher_act_item(struct parcel_writer *w, const char *pkg, const char *act,
                                 uint32_t magic_tail)
{
    pw_u32(w, 1U); /* slice item present */
    pw_u32(w, 1U); /* mActivityInfo present */
    /* ActivityInfo -> ComponentInfo -> PackageItemInfo */
    pw_str8(w, act);
    pw_str8(w, pkg);
    pw_u32(w, 0x7F0A0001U); /* labelRes */
    pw_u32(w, 0U);          /* nonLocalizedLabel = null */
    pw_u32(w, 0x7F080001U); /* icon */
    pw_u32(w, 0U);          /* logo */
    pw_u32(w, 0xFFFFFFFFU); /* metaData = null */
    pw_u32(w, 0U);          /* banner */
    pw_u32(w, 0U);          /* showUserIcon */
    pw_u32(w, 0U);          /* isArchived */
    /* Nested ApplicationInfo (squashed=0) — must NOT false-trigger item boundary */
    pw_u32(w, 0U);          /* not squashed */
    pw_str8(w, "com.example.App");
    pw_str8(w, pkg);
    pw_u32(w, 0x7F0A0001U);
    pw_u32(w, 0U);
    pw_u32(w, 0x7F080001U);
    pw_u32(w, 0U);
    pw_u32(w, 0xFFFFFFFFU);
    pw_u32(w, 0U);
    pw_u32(w, 0U);
    pw_u32(w, magic_tail);
}

static void test_v02_tests2_duck_fixes(void)
{
    char out[512];
    khush_policy_init();
    khush_binder_state_init();
    g_khush.binder_active = 3;
    g_khush.vfs_mode = 3;
    g_khush.dents_active = 1;
    g_khush.prio_mask = 15;

    assert(khush_ctl_exec("sdk 36", out, sizeof(out)) == 0);
    assert(khush_ctl_exec("code 8 26 1", out, sizeof(out)) == 0);  /* IPackageInstaller.createSession */
    assert(khush_ctl_exec("code 3 13 5", out, sizeof(out)) == 0);  /* ILauncherApps.getLauncherActivities */
    assert(khush_ctl_exec("code 4 16 14", out, sizeof(out)) == 0); /* IActivityManager.broadcastIntentWithFeature */
    assert(khush_ctl_exec("tx_begin", out, sizeof(out)) == 0);
    assert(khush_ctl_exec("watch 10514 63 com.eltavine.duckdetector", out, sizeof(out)) == 0);
    assert(khush_ctl_exec("hide 10301 com.rifsxd.ksunext", out, sizeof(out)) == 0);
    assert(khush_ctl_exec("hide 10302 bin.mt.plus.canary", out, sizeof(out)) == 0);
    assert(khush_ctl_exec("tx_commit", out, sizeof(out)) == 0);

    struct parcel_writer w;
    struct khush_binder_tx_data tr;
    int dead = 0;

    /* 1. IPackageInstaller.createSession(SessionParams) rewrites appPackageName + originatingUid */
    {
        pw_init(&w);
        pw_iface_a11(&w, "android.content.pm.IPackageInstaller");
        pw_u32(&w, 1U);           /* SessionParams present */
        pw_u32(&w, 2U);           /* MODE_INHERIT_EXISTING */
        pw_u32(&w, 0U);           /* installFlags */
        pw_u32(&w, 0U);           /* installLocation */
        pw_u32(&w, 0U);           /* installReason */
        pw_u32(&w, 0U);           /* installScenario (API 31+) */
        pw_u32(&w, 0xFFFFFFFFU);  /* sizeBytes lo (-1) */
        pw_u32(&w, 0xFFFFFFFFU);  /* sizeBytes hi (-1) */
        pw_str16(&w, "com.rifsxd.ksunext");
        pw_u32(&w, 0xFFFFFFFFU);  /* appIcon = null Parcelable */
        pw_str16(&w, NULL);       /* appLabel = null */
        pw_u32(&w, 0xFFFFFFFFU);  /* originatingUri = null Parcelable */
        pw_u32(&w, 10301U);       /* originatingUid (hidden!) */
        memcpy(g_kbuf, w.buf, w.pos);
        g_kbuf_size = w.pos;
        memset(&tr, 0, sizeof(tr));
        tr.code = 1U; tr.data_size = w.pos; tr.data_buffer = (uint64_t)(uintptr_t)w.buf;
        assert(khush_binder_plan_tx(10514U, 9101U, &tr, &dead) == 1 && dead == 0);
        khush_binder_apply_kbuf_patches(9101U, (void *)1, g_kbuf, 0ULL, g_kbuf_size);
        assert(memmem(g_kbuf, g_kbuf_size, "k\0s\0u\0n\0e\0x\0t\0", 14U) == NULL);
        uint32_t orig_uid_le = 10301U;
        assert(memmem(g_kbuf, g_kbuf_size, &orig_uid_le, 4U) == NULL);
        khush_binder_clear_kbuf_patches(9101U);

        /* Visible app in SessionParams stays untouched */
        pw_init(&w);
        pw_iface_a11(&w, "android.content.pm.IPackageInstaller");
        pw_u32(&w, 1U); pw_u32(&w, 2U); pw_u32(&w, 0U); pw_u32(&w, 0U); pw_u32(&w, 0U); pw_u32(&w, 0U);
        pw_u32(&w, 0xFFFFFFFFU); pw_u32(&w, 0xFFFFFFFFU);
        pw_str16(&w, "com.android.settings");
        pw_u32(&w, 0xFFFFFFFFU); pw_str16(&w, NULL); pw_u32(&w, 0xFFFFFFFFU); pw_u32(&w, 0xFFFFFFFFU);
        tr.data_size = w.pos; tr.data_buffer = (uint64_t)(uintptr_t)w.buf;
        assert(khush_binder_plan_tx(10514U, 9102U, &tr, &dead) == 0);
    }

    /* 2. ILauncherApps.getLauncherActivities(null) excises LauncherActivityInfoInternal completely */
    {
        pw_init(&w);
        pw_iface_a11(&w, "android.content.pm.ILauncherApps");
        pw_str16(&w, "com.eltavine.duckdetector"); /* callingPackage */
        pw_str16(&w, NULL);                        /* packageName = null (all launcher acts) */
        memset(&tr, 0, sizeof(tr));
        tr.code = 5U; tr.data_size = w.pos; tr.data_buffer = (uint64_t)(uintptr_t)w.buf;
        assert(khush_binder_plan_tx(10514U, 9103U, &tr, &dead) == 1 && dead == 0);

        struct parcel_writer rep;
        pw_init(&rep);
        pw_u32(&rep, 0U); /* no exception */
        pw_u32(&rep, 1U); /* non-null ParceledListSlice */
        pw_u32(&rep, 3U); /* orig_N = 3 */
        pw_str16(&rep, "android.content.pm.LauncherActivityInfoInternal");
        pw_launcher_act_item(&rep, "com.visible.one", "com.visible.one.Main", 0xDD000001U);
        pw_launcher_act_item(&rep, "com.rifsxd.ksunext", "com.rifsxd.ksunext.ui.MainActivity", 0xDD000002U);
        pw_launcher_act_item(&rep, "com.visible.two", "com.visible.two.Main", 0xDD000003U);
        deliver_reply(10514U, 9103U, KHUSH_BR_REPLY, rep.buf, rep.pos, NULL, 0ULL);
        assert(khush_read_u32(rep.buf, 8U) == 2U);
        uint32_t m2 = 0xDD000003U;
        uint8_t *end_mark = (uint8_t *)memmem(rep.buf, rep.pos, &m2, 4U);
        assert(end_mark != NULL);
        size_t active_len = (size_t)(end_mark - rep.buf) + 4U;
        assert(active_len < rep.pos);
        assert(memmem(rep.buf, active_len, "com.visible.one", 15U) != NULL);
        assert(memmem(rep.buf, active_len, "com.visible.two", 15U) != NULL);
        assert(memmem(rep.buf, active_len, "com.rifsxd.ksunext", 18U) == NULL);
        assert(memmem(rep.buf, active_len, "z.k", 3U) == NULL);
    }

    /* 3. Out-of-order broadcast callback restoration for two same-length (18-char) hidden packages */
    {
        uint8_t kbuf1[512], kbuf2[512];
        uint32_t ksz1 = 0, ksz2 = 0;

        /* Broadcast #1: com.rifsxd.ksunext (18 chars) */
        pw_init(&w);
        pw_iface_a11(&w, "android.app.IActivityManager");
        pw_u32(&w, 0U); /* caller */
        pw_str8(&w, "com.rifsxd.ksunext");
        pw_str16(&w, "com.rifsxd.ksunext");
        memcpy(g_kbuf, w.buf, w.pos);
        g_kbuf_size = w.pos;
        memset(&tr, 0, sizeof(tr));
        tr.code = 14U; tr.data_size = w.pos; tr.data_buffer = (uint64_t)(uintptr_t)w.buf;
        assert(khush_binder_plan_tx(10514U, 9104U, &tr, &dead) == 1 && dead == 0);
        khush_binder_apply_kbuf_patches(9104U, (void *)1, g_kbuf, 0ULL, g_kbuf_size);
        memcpy(kbuf1, g_kbuf, g_kbuf_size); ksz1 = (uint32_t)g_kbuf_size;
        khush_binder_clear_kbuf_patches(9104U);
        assert(memmem(kbuf1, ksz1, "com.rifsxd.ksunext", 18U) == NULL);
        assert(memmem(kbuf1, ksz1, "z.ka45678901234567", 18U) != NULL);

        /* Broadcast #2: bin.mt.plus.canary (ALSO 18 chars!) */
        pw_init(&w);
        pw_iface_a11(&w, "android.app.IActivityManager");
        pw_u32(&w, 0U);
        pw_str8(&w, "bin.mt.plus.canary");
        pw_str16(&w, "bin.mt.plus.canary");
        memcpy(g_kbuf, w.buf, w.pos);
        g_kbuf_size = w.pos;
        tr.data_size = w.pos; tr.data_buffer = (uint64_t)(uintptr_t)w.buf;
        assert(khush_binder_plan_tx(10514U, 9105U, &tr, &dead) == 1 && dead == 0);
        khush_binder_apply_kbuf_patches(9105U, (void *)1, g_kbuf, 0ULL, g_kbuf_size);
        memcpy(kbuf2, g_kbuf, g_kbuf_size); ksz2 = (uint32_t)g_kbuf_size;
        khush_binder_clear_kbuf_patches(9105U);
        assert(memmem(kbuf2, ksz2, "bin.mt.plus.canary", 18U) == NULL);
        assert(memmem(kbuf2, ksz2, "z.kb45678901234567", 18U) != NULL);

        /* Deliver Callback #2 FIRST via BR_TRANSACTION_SEC_CTX on a DIFFERENT Binder pool thread (tid=9999) */
        struct parcel_writer cb2;
        pw_init(&cb2);
        pw_iface_a11(&cb2, "android.app.IApplicationThread");
        pw_u32(&cb2, 0U); /* receiver binder */
        pw_u32(&cb2, 1U); /* Intent present */
        pw_str8(&cb2, "com.duck.TEST_ACTION");
        pw_str8(&cb2, "z.kb45678901234567");
        pw_str16(&cb2, "z.kb45678901234567");

        uint8_t rbuf[128];
        uint32_t br_sec = KHUSH_BR_TRANSACTION_SEC_CTX;
        struct khush_binder_tx_data cbtr;
        memset(&cbtr, 0, sizeof(cbtr));
        cbtr.code = 23U;
        cbtr.data_size = cb2.pos;
        cbtr.data_buffer = (uint64_t)(uintptr_t)cb2.buf;
        uint64_t secctx = 0ULL;
        memcpy(rbuf, &br_sec, 4U);
        memcpy(rbuf + 4U, &cbtr, sizeof(cbtr));
        memcpy(rbuf + 4U + sizeof(cbtr), &secctx, 8U);

        struct khush_binder_write_read bwr;
        memset(&bwr, 0, sizeof(bwr));
        bwr.read_buffer = (uint64_t)(uintptr_t)rbuf;
        bwr.read_size = sizeof(rbuf);
        bwr.read_consumed = 0ULL;
        struct khush_ioctl_ctx ictx;
        assert(khush_binder_on_ioctl_enter(10514U, 9999U, &bwr, 0, &ictx) == 1);
        bwr.read_consumed = 4U + sizeof(cbtr) + 8U;
        khush_binder_on_ioctl_exit(10514U, &ictx);
        assert(memmem(cb2.buf, cb2.pos, "bin.mt.plus.canary", 18U) != NULL);
        assert(memmem(cb2.buf, cb2.pos, "b\0i\0n\0.\0m\0t\0.\0p\0l\0u\0s\0.\0c\0a\0n\0a\0r\0y\0", 36U) != NULL);
        assert(memmem(cb2.buf, cb2.pos, "z.kb", 4U) == NULL);

        /* Deliver Callback #1 SECOND via BR_TRANSACTION (IIntentReceiver) */
        struct parcel_writer cb1;
        pw_init(&cb1);
        pw_iface_a11(&cb1, "android.content.IIntentReceiver");
        pw_u32(&cb1, 1U);
        pw_str8(&cb1, "z.ka45678901234567");
        uint32_t br_tx = KHUSH_BR_TRANSACTION;
        memset(&cbtr, 0, sizeof(cbtr));
        cbtr.code = 1U;
        cbtr.data_size = cb1.pos;
        cbtr.data_buffer = (uint64_t)(uintptr_t)cb1.buf;
        memcpy(rbuf, &br_tx, 4U);
        memcpy(rbuf + 4U, &cbtr, sizeof(cbtr));
        bwr.read_consumed = 0ULL;
        assert(khush_binder_on_ioctl_enter(10514U, 9998U, &bwr, 0, &ictx) == 1);
        bwr.read_consumed = 4U + sizeof(cbtr);
        khush_binder_on_ioctl_exit(10514U, &ictx);
        assert(memmem(cb1.buf, cb1.pos, "com.rifsxd.ksunext", 18U) != NULL);
        assert(memmem(cb1.buf, cb1.pos, "z.ka", 4U) == NULL);
    }

    printf("[PASS] v02_tests2_duck_fixes\n");
}

int main(void)
{
    test_parcel_parsers();
    test_uapi_and_paths();
    test_ctl_ino_filldir_and_dents();
    test_kbuf_binder_and_reply_filters();
    test_multiuser_compat_and_edge_cases();
    test_visibility_modes_and_gates();
    test_debug_trace_ring();
    test_inode_generation();
    test_dirent_buffer_compaction();
    test_multithread_policy_stress();
    test_v02_beta2_regressions();
    test_v02_beta4_regressions();
    test_v02_tests1_fixes();
    test_v02_tests2_duck_fixes();
    printf("ALL 14 SUITES PASSED\n");
    return 0;
}
