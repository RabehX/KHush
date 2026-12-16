/* SPDX-License-Identifier: GPL-3.0-or-later */

#define _GNU_SOURCE
#include <assert.h>
#include <sched.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#include "../core/core.h"
#include "../core/parcel.h"
#include "../core/path.h"
#include "../core/uapi.h"

static uint8_t g_kbuf[65536];
static volatile uint64_t g_sink;

unsigned long khush_os_lock(khush_lock_t *l) { (void)l; return 0; }
void khush_os_unlock(khush_lock_t *l, unsigned long f) { (void)l; (void)f; }

int khush_os_copy_from_user(void *dst, const void *uaddr, size_t n)
{
    if (!dst || !uaddr || n == 0) return -1;
    memcpy(dst, uaddr, n);
    return 0;
}

int khush_os_copy_to_user(void *uaddr, const void *src, size_t n)
{
    if (!uaddr || !src || n == 0) return -1;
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

const char *khush_os_backend_name(void) { return "bench"; }

static inline uint64_t now_ns(void)
{
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC_RAW, &ts);
    return (uint64_t)ts.tv_sec * 1000000000ULL + (uint64_t)ts.tv_nsec;
}

static int cmp_double(const void *a, const void *b)
{
    double da = *(const double *)a;
    double db = *(const double *)b;
    return (da > db) - (da < db);
}

#define BENCH_RUNS 7

struct bench_result {
    const char *group;
    const char *name;
    uint64_t    iters_per_run;
    double      median_ns;
    double      min_ns;
    double      max_ns;
    double      mops;
    double      samples_ns[BENCH_RUNS];
    const char *note;
};

static struct bench_result g_results[80];
static int g_nresults;

typedef uint64_t (*bench_fn_t)(uint64_t iters, void *ctx);

static void run_bench(const char *group, const char *name,
                      uint64_t warmup_iters, uint64_t run_iters,
                      bench_fn_t fn, void *ctx, const char *note)
{
    g_sink ^= fn(warmup_iters, ctx);

    double samples[BENCH_RUNS];
    for (int r = 0; r < BENCH_RUNS; r++) {
        uint64_t t0 = now_ns();
        uint64_t acc = fn(run_iters, ctx);
        uint64_t t1 = now_ns();
        g_sink ^= acc;
        samples[r] = (double)(t1 - t0) / (double)run_iters;
    }

    double sorted[BENCH_RUNS];
    memcpy(sorted, samples, sizeof(sorted));
    qsort(sorted, BENCH_RUNS, sizeof(double), cmp_double);

    struct bench_result *res = &g_results[g_nresults++];
    res->group = group;
    res->name = name;
    res->iters_per_run = run_iters;
    res->median_ns = sorted[BENCH_RUNS / 2];
    res->min_ns = sorted[0];
    res->max_ns = sorted[BENCH_RUNS - 1];
    res->mops = (res->median_ns > 0.0) ? (1000.0 / res->median_ns) : 0.0;
    memcpy(res->samples_ns, samples, sizeof(samples));
    res->note = note ? note : "";

    printf("%-14s %-44s %9.2f ns/op  %8.3f Mops/s  [min=%.2f max=%.2f]  %s\n",
           res->group, res->name, res->median_ns, res->mops,
           res->min_ns, res->max_ns, res->note);
}

struct parcel_writer {
    uint8_t  *buf;
    uint32_t  cap;
    uint32_t  pos;
};

static void pw_init(struct parcel_writer *w, uint8_t *buf, uint32_t cap)
{
    w->buf = buf;
    w->cap = cap;
    w->pos = 0;
    memset(buf, 0, cap);
}

static void pw_u32(struct parcel_writer *w, uint32_t v)
{
    assert(w->pos + 4U <= w->cap);
    w->buf[w->pos++] = (uint8_t)(v & 0xFFU);
    w->buf[w->pos++] = (uint8_t)((v >> 8) & 0xFFU);
    w->buf[w->pos++] = (uint8_t)((v >> 16) & 0xFFU);
    w->buf[w->pos++] = (uint8_t)((v >> 24) & 0xFFU);
}

static void pw_str16(struct parcel_writer *w, const char *s)
{
    if (!s) { pw_u32(w, 0xFFFFFFFFU); return; }
    uint32_t len = (uint32_t)strlen(s);
    pw_u32(w, len);
    assert(w->pos + (len + 1U) * 2U + 4U <= w->cap);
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
    assert(w->pos + len + 5U <= w->cap);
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

static void pw_appinfo_item(struct parcel_writer *w, const char *pkg, int pad_words)
{
    pw_u32(w, 1U);
    pw_u32(w, 0U);
    pw_str8(w, NULL);
    pw_str8(w, pkg);
    pw_u32(w, 0x7F080001U);
    pw_u32(w, 0U);
    pw_u32(w, 0x7F070001U);
    pw_u32(w, 0U);
    pw_u32(w, 0xFFFFFFFFU);
    pw_u32(w, 0U);
    pw_u32(w, (uint32_t)-10000);
    for (int i = 0; i < pad_words; i++) pw_u32(w, 0x11220000U + (uint32_t)i);
}

static void pw_pkginfo_item(struct parcel_writer *w, const char *pkg, int pad_words)
{
    pw_u32(w, 1U);
    pw_str8(w, pkg);
    pw_u32(w, 0xFFFFFFFFU);
    pw_u32(w, 100U);
    pw_u32(w, 0U);
    pw_str8(w, "1.0.0");
    pw_u32(w, 0U);
    pw_u32(w, 0xFFFFFFFFU);
    pw_str8(w, NULL);
    pw_u32(w, 0U);
    pw_appinfo_item(w, pkg, pad_words);
}

static char g_hidden_pkgs[32][48];
static uint16_t g_benign_u16[64];
static uint32_t g_benign_u16_len;
static uint8_t  g_benign_u8[64];
static uint32_t g_benign_u8_len;
static uint16_t g_other_u16[64];
static uint32_t g_other_u16_len;

static void init_policy_empty(void)
{
    khush_policy_init();
    khush_binder_state_init();
    khush_policy_code_add(KHUSH_IFACE_PMS, KHUSH_TX_KIND_PKG_ARG0, 10);
    khush_policy_code_add(KHUSH_IFACE_PMS, KHUSH_TX_KIND_BULK_APPS, 16);
    khush_policy_code_add(KHUSH_IFACE_PMS, KHUSH_TX_KIND_INTENT, 23);
    khush_policy_code_add(KHUSH_IFACE_PMS, KHUSH_TX_KIND_RESOLVE_SINGLE, 22);
    khush_policy_code_add(KHUSH_IFACE_PMN, KHUSH_TX_KIND_UID_ARRAY, 24);
}

static void init_policy_populated(void)
{
    init_policy_empty();
    khush_policy_tx_begin();
    for (uint32_t i = 0; i < 16U; i++) {
        assert(khush_policy_watch_add(10100U + i, KHUSH_PROFILE_STRICT) == 0);
    }
    for (uint32_t i = 0; i < 32U; i++) {
        snprintf(g_hidden_pkgs[i], sizeof(g_hidden_pkgs[i]), "com.hidden.tool%02u", i);
        assert(khush_policy_hide_add(10300U + i, g_hidden_pkgs[i]) == 0);
    }
    assert(khush_policy_hidepath_add("/sdcard/MT2") == 0);
    assert(khush_policy_hidepath_add("/sdcard/TWRP") == 0);
    assert(khush_policy_hidepath_add("/sdcard/Magisk") == 0);
    assert(khush_policy_hidepath_add("/sdcard/KernelSU") == 0);
    assert(khush_policy_hidepath_add("/data/local/tmp/secret1") == 0);
    assert(khush_policy_hidepath_add("/data/local/tmp/secret2") == 0);
    assert(khush_policy_hidepath_add("/data/adb/modules") == 0);
    assert(khush_policy_hidepath_add("/data/adb/ksu") == 0);
    for (uint32_t i = 0; i < 256U; i++) {
        assert(khush_policy_ino_add(266338402U, 500000ULL + i * 17ULL) == 0);
    }
    khush_policy_set_counts(6, 2);
    khush_policy_tx_commit();
}

static void init_policy_allowlist(void)
{
    init_policy_empty();
    khush_policy_tx_begin();
    assert(khush_policy_watch_add_ex(10105U, KHUSH_PROFILE_STRICT | KHUSH_FLAG_ALLOWLIST,
                                     "com.iso.watcher") == 0);

    for (uint32_t i = 0; i < 198U; i++) {
        char pkg[48];
        snprintf(pkg, sizeof(pkg), "com.android.syspkg%03u", i);
        assert(khush_policy_allow_add(pkg, 10400U + i) == 0);
    }
    assert(khush_policy_allow_add("com.google.android.gms", 10700U) == 0);
    assert(khush_policy_allow_add("com.google.android.trichromelibrary", 10701U) == 0);
    for (uint32_t i = 0; i < 32U; i++) {
        snprintf(g_hidden_pkgs[i], sizeof(g_hidden_pkgs[i]), "com.hidden.tool%02u", i);
        assert(khush_policy_hide_add(10300U + i, g_hidden_pkgs[i]) == 0);
    }
    for (uint32_t i = 0; i < 64U; i++) {
        char ipkg[48];
        snprintf(ipkg, sizeof(ipkg), "com.thirdparty.app%02u", i);
        assert(khush_policy_iso_add(ipkg) == 0);
    }
    for (uint32_t i = 0; i < 256U; i++) {
        uint32_t owner = (i == 128U) ? 10105U : (10800U + (i & 63U));
        assert(khush_policy_ino_add_ex(266338402U, 500000ULL + i * 17ULL, owner, 1) == 0);
    }
    khush_policy_tx_commit();
}

static uint32_t g_nonwatch_uids_app[64];
static uint32_t g_nonwatch_uid_bloom_fp;

static void prepare_uid_sets(void)
{
    for (uint32_t i = 0; i < 64U; i++) g_nonwatch_uids_app[i] = 10500U + i;
    g_nonwatch_uid_bloom_fp = 0;
    uint64_t wbm = g_khush.watch_bloom64;
    for (uint32_t u = 10500U; u < 12000U; u++) {
        if ((wbm & khush_bloom_bit32(u)) != 0ULL) {
            g_nonwatch_uid_bloom_fp = u;
            break;
        }
    }
    if (!g_nonwatch_uid_bloom_fp) g_nonwatch_uid_bloom_fp = 10501U;

    const char *benign = "com.google.android.gms";
    g_benign_u8_len = (uint32_t)strlen(benign);
    memcpy(g_benign_u8, benign, g_benign_u8_len + 1U);
    g_benign_u16_len = g_benign_u8_len;
    for (uint32_t i = 0; i <= g_benign_u16_len; i++) g_benign_u16[i] = (uint16_t)benign[i];

    const char *other = "com.thirdparty.app15";
    g_other_u16_len = (uint32_t)strlen(other);
    for (uint32_t i = 0; i <= g_other_u16_len; i++) g_other_u16[i] = (uint16_t)other[i];
}

static inline int khush_should_hide_path_guarded(uint32_t uid, const char *abs_path)
{
    if (__builtin_expect(!khush_gate_open(KHUSH_GATE_VFS_PATH), 1)) return 0;
    if (__builtin_expect(!khush_fast_watch_possible(uid), 1)) return 0;
    uint32_t wflags = khush_get_watch_flags(uid);
    if ((wflags & KHUSH_FLAG_VFS_STAT) == 0U) return 0;
    return khush_match_resolved_path_for(uid, wflags, abs_path);
}

static inline int khush_should_hide_ino_guarded(uint32_t uid, uint32_t dev, uint64_t ino)
{
    if (__builtin_expect(!khush_gate_open(KHUSH_GATE_VFS_INO), 1)) return 0;
    if (__builtin_expect(!khush_fast_watch_possible(uid), 1)) return 0;
    uint32_t wflags = khush_get_watch_flags(uid);
    if ((wflags & KHUSH_FLAG_VFS_STAT) == 0U) return 0;
    return khush_is_hidden_ino_for(uid, wflags, dev, ino);
}

static uint64_t bm_watch_flags_nonwatched_sys(uint64_t iters, void *ctx)
{
    (void)ctx;
    uint64_t sum = 0;
    for (uint64_t i = 0; i < iters; i++) {
        uint32_t u = (uint32_t)(i & 1U) ? 1000U : 0U;
        __asm__ volatile("" : "+r"(u));
        sum += khush_get_watch_flags(u);
    }
    return sum;
}

static uint64_t bm_watch_flags_nonwatched_app_mix(uint64_t iters, void *ctx)
{
    (void)ctx;
    uint64_t sum = 0;
    for (uint64_t i = 0; i < iters; i++) {
        uint32_t u = g_nonwatch_uids_app[i & 63U];
        __asm__ volatile("" : "+r"(u));
        sum += khush_get_watch_flags(u);
    }
    return sum;
}

static uint64_t bm_watch_flags_nonwatched_bloom_fp(uint64_t iters, void *ctx)
{
    (void)ctx;
    uint32_t u0 = g_nonwatch_uid_bloom_fp;
    uint64_t sum = 0;
    for (uint64_t i = 0; i < iters; i++) {
        uint32_t u = u0;
        __asm__ volatile("" : "+r"(u));
        sum += khush_get_watch_flags(u);
    }
    return sum;
}

static uint64_t bm_should_hide_path_nonwatched(uint64_t iters, void *ctx)
{
    const char *p = (const char *)ctx;
    uint64_t sum = 0;
    for (uint64_t i = 0; i < iters; i++) {
        uint32_t u = g_nonwatch_uids_app[i & 63U];
        __asm__ volatile("" : "+r"(u));
        sum += (uint64_t)khush_should_hide_path_guarded(u, p);
    }
    return sum;
}

static uint64_t bm_should_hide_ino_nonwatched(uint64_t iters, void *ctx)
{
    (void)ctx;
    uint64_t sum = 0;
    for (uint64_t i = 0; i < iters; i++) {
        uint32_t u = g_nonwatch_uids_app[i & 63U];
        __asm__ volatile("" : "+r"(u));
        sum += (uint64_t)khush_should_hide_ino_guarded(u, 266338402U, 999999ULL + (i & 255U));
    }
    return sum;
}

static uint64_t bm_should_hide_prio_nonwatched(uint64_t iters, void *ctx)
{
    (void)ctx;
    uint64_t sum = 0;
    for (uint64_t i = 0; i < iters; i++) {
        uint32_t u = g_nonwatch_uids_app[i & 63U];
        __asm__ volatile("" : "+r"(u));
        sum += (uint64_t)khush_should_hide_prio(u, KHUSH_PRIO_USER, 10305, KHUSH_PRIO_USER);
    }
    return sum;
}

static uint64_t bm_watched_get_flags_hit(uint64_t iters, void *ctx)
{
    (void)ctx;
    uint64_t sum = 0;
    for (uint64_t i = 0; i < iters; i++) {
        uint32_t u = 10100U + (uint32_t)(i & 15U);
        __asm__ volatile("" : "+r"(u));
        sum += khush_get_watch_flags(u);
    }
    return sum;
}

static uint64_t bm_watched_is_hidden_uid_miss_mix(uint64_t iters, void *ctx)
{
    (void)ctx;
    uint64_t sum = 0;
    for (uint64_t i = 0; i < iters; i++) {
        uint32_t u = g_nonwatch_uids_app[i & 63U];
        __asm__ volatile("" : "+r"(u));
        sum += (uint64_t)khush_is_hidden_uid(u);
    }
    return sum;
}

static uint64_t bm_watched_is_hidden_utf16_miss(uint64_t iters, void *ctx)
{
    (void)ctx;
    uint64_t sum = 0;
    for (uint64_t i = 0; i < iters; i++) {
        uint32_t len = g_benign_u16_len;
        __asm__ volatile("" : "+r"(len));
        sum += (uint64_t)khush_is_hidden_utf16(g_benign_u16, len);
    }
    return sum;
}

static uint64_t bm_watched_is_hidden_utf8_miss(uint64_t iters, void *ctx)
{
    (void)ctx;
    uint64_t sum = 0;
    for (uint64_t i = 0; i < iters; i++) {
        uint32_t len = g_benign_u8_len;
        __asm__ volatile("" : "+r"(len));
        sum += (uint64_t)khush_is_hidden_utf8(g_benign_u8, len);
    }
    return sum;
}

static uint64_t bm_watched_path_miss(uint64_t iters, void *ctx)
{
    const char *p = (const char *)ctx;
    uint64_t sum = 0;
    for (uint64_t i = 0; i < iters; i++) {
        uint32_t u = 10108U;
        __asm__ volatile("" : "+r"(u));
        sum += (uint64_t)khush_should_hide_path_guarded(u, p);
    }
    return sum;
}

static uint64_t bm_watched_ino_miss(uint64_t iters, void *ctx)
{
    (void)ctx;
    uint64_t sum = 0;
    for (uint64_t i = 0; i < iters; i++) {
        uint32_t u = 10108U;
        uint64_t ino = 9000000ULL + (i & 1023U);
        __asm__ volatile("" : "+r"(u), "+r"(ino));
        sum += (uint64_t)khush_should_hide_ino_guarded(u, 266338402U, ino);
    }
    return sum;
}

struct binder_tx_ctx {
    uint8_t  parcel[2048];
    uint32_t len;
    uint32_t code;
    uint32_t uid;
    uint32_t tid;
};

static uint64_t bm_binder_plan_miss(uint64_t iters, void *vctx)
{
    struct binder_tx_ctx *c = (struct binder_tx_ctx *)vctx;
    struct khush_binder_tx_data tr;
    memset(&tr, 0, sizeof(tr));
    tr.code = c->code;
    tr.data_size = c->len;
    tr.data_buffer = (uint64_t)(uintptr_t)c->parcel;

    uint64_t sum = 0;
    for (uint64_t i = 0; i < iters; i++) {
        int dead = 0;
        sum += (uint64_t)khush_binder_plan_tx(c->uid, c->tid, &tr, &dead);
    }
    return sum;
}

static uint64_t bm_binder_plan_and_kbuf_patch(uint64_t iters, void *vctx)
{
    struct binder_tx_ctx *c = (struct binder_tx_ctx *)vctx;
    struct khush_binder_tx_data tr;
    memset(&tr, 0, sizeof(tr));
    tr.code = c->code;
    tr.data_size = c->len;
    tr.data_buffer = (uint64_t)(uintptr_t)c->parcel;

    uint64_t sum = 0;
    for (uint64_t i = 0; i < iters; i++) {
        int dead = 0;
        int rc = khush_binder_plan_tx(c->uid, c->tid, &tr, &dead);
        if (rc) {
            khush_binder_apply_kbuf_patches(c->tid, (void *)1, g_kbuf, 0, c->len);
            khush_binder_clear_kbuf_patches(c->tid);
        }
        sum += (uint64_t)rc;
    }
    return sum;
}

#define SLICE_RING 64
struct slice_bench_ctx {
    uint8_t  req_parcel[256];
    uint32_t req_len;
    uint8_t  tpl_reply[32768];
    uint32_t tpl_len;
    uint8_t *ring[SLICE_RING];
    uint32_t uid;
    uint32_t tid;
};

static void slice_ctx_reset_ring(struct slice_bench_ctx *c)
{
    for (int i = 0; i < SLICE_RING; i++) {
        memcpy(c->ring[i], c->tpl_reply, c->tpl_len);
    }
}

static void run_slice_bench(const char *name, struct slice_bench_ctx *c, int batches_per_run, const char *note)
{
    struct khush_binder_tx_data req_tr;
    memset(&req_tr, 0, sizeof(req_tr));
    req_tr.code = 16;
    req_tr.data_size = c->req_len;
    req_tr.data_buffer = (uint64_t)(uintptr_t)c->req_parcel;

    struct { uint32_t cmd; struct khush_binder_tx_data tr; } __attribute__((packed)) br_pkt;
    memset(&br_pkt, 0, sizeof(br_pkt));
    br_pkt.cmd = KHUSH_BR_REPLY;
    br_pkt.tr.data_size = c->tpl_len;

    struct khush_binder_write_read bwr;
    memset(&bwr, 0, sizeof(bwr));
    bwr.read_buffer = (uint64_t)(uintptr_t)&br_pkt;
    bwr.read_size = sizeof(br_pkt);

    slice_ctx_reset_ring(c);
    {
        int dead = 0;
        assert(khush_binder_plan_tx(c->uid, c->tid, &req_tr, &dead) == 1);
        br_pkt.tr.data_buffer = (uint64_t)(uintptr_t)c->ring[0];
        bwr.read_consumed = 0;
        struct khush_ioctl_ctx ictx;
        assert(khush_binder_on_ioctl_enter(c->uid, c->tid, &bwr, 0, &ictx) == 1);
        bwr.read_consumed = sizeof(br_pkt);
        khush_binder_on_ioctl_exit(c->uid, &ictx);
        assert(khush_read_u32(c->ring[0], 8U) == 56U);
    }

    for (int b = 0; b < 2; b++) {
        slice_ctx_reset_ring(c);
        for (int i = 0; i < SLICE_RING; i++) {
            int dead = 0;
            khush_binder_plan_tx(c->uid, c->tid, &req_tr, &dead);
            br_pkt.tr.data_buffer = (uint64_t)(uintptr_t)c->ring[i];
            bwr.read_consumed = 0;
            struct khush_ioctl_ctx ictx;
            khush_binder_on_ioctl_enter(c->uid, c->tid, &bwr, 0, &ictx);
            bwr.read_consumed = sizeof(br_pkt);
            khush_binder_on_ioctl_exit(c->uid, &ictx);
        }
    }

    double samples[BENCH_RUNS];
    uint64_t total_ops = (uint64_t)batches_per_run * SLICE_RING;
    for (int r = 0; r < BENCH_RUNS; r++) {
        uint64_t acc_ns = 0;
        uint64_t acc_val = 0;
        for (int b = 0; b < batches_per_run; b++) {
            slice_ctx_reset_ring(c);
            uint64_t t0 = now_ns();
            for (int i = 0; i < SLICE_RING; i++) {
                int dead = 0;
                khush_binder_plan_tx(c->uid, c->tid, &req_tr, &dead);
                br_pkt.tr.data_buffer = (uint64_t)(uintptr_t)c->ring[i];
                bwr.read_consumed = 0;
                struct khush_ioctl_ctx ictx;
                khush_binder_on_ioctl_enter(c->uid, c->tid, &bwr, 0, &ictx);
                bwr.read_consumed = sizeof(br_pkt);
                khush_binder_on_ioctl_exit(c->uid, &ictx);
                acc_val += khush_read_u32(c->ring[i], 8U);
            }
            uint64_t t1 = now_ns();
            acc_ns += (t1 - t0);
        }
        g_sink ^= acc_val;
        samples[r] = (double)acc_ns / (double)total_ops;
    }

    double sorted[BENCH_RUNS];
    memcpy(sorted, samples, sizeof(sorted));
    qsort(sorted, BENCH_RUNS, sizeof(double), cmp_double);

    struct bench_result *res = &g_results[g_nresults++];
    res->group = "hotpath3_ipc";
    res->name = name;
    res->iters_per_run = total_ops;
    res->median_ns = sorted[BENCH_RUNS / 2];
    res->min_ns = sorted[0];
    res->max_ns = sorted[BENCH_RUNS - 1];
    res->mops = (res->median_ns > 0.0) ? (1000.0 / res->median_ns) : 0.0;
    memcpy(res->samples_ns, samples, sizeof(samples));
    res->note = note;

    printf("%-14s %-44s %9.2f ns/op  %8.3f Mops/s  [min=%.2f max=%.2f]  %s\n",
           res->group, res->name, res->median_ns, res->mops,
           res->min_ns, res->max_ns, res->note);
}

static uint64_t bm_vfs_cwalk_match(uint64_t iters, void *ctx)
{
    const char *p = (const char *)ctx;
    uint64_t sum = 0;
    for (uint64_t i = 0; i < iters; i++) {
        const char *q = p;
        __asm__ volatile("" : "+r"(q));
        sum += (uint64_t)khush_match_resolved_path(q);
    }
    return sum;
}

static uint64_t bm_vfs_canonicalize_only(uint64_t iters, void *ctx)
{
    const char *p = (const char *)ctx;
    char out[512];
    uint64_t sum = 0;
    for (uint64_t i = 0; i < iters; i++) {
        int had = 0;
        const char *q = p;
        __asm__ volatile("" : "+r"(q));
        sum += (uint64_t)khush_canonicalize_path_ex(q, out, sizeof(out), &had);
    }
    return sum;
}

static uint64_t bm_vfs_ino_hit(uint64_t iters, void *ctx)
{
    (void)ctx;
    uint64_t sum = 0;
    for (uint64_t i = 0; i < iters; i++) {
        uint64_t ino = 500000ULL + (128ULL + (i & 31U)) * 17ULL;
        __asm__ volatile("" : "+r"(ino));
        sum += (uint64_t)khush_is_hidden_ino(266338402U, ino);
    }
    return sum;
}

static uint64_t bm_vfs_ino_miss(uint64_t iters, void *ctx)
{
    (void)ctx;
    uint64_t sum = 0;
    for (uint64_t i = 0; i < iters; i++) {
        uint64_t ino = 9000000ULL + (i & 1023U);
        __asm__ volatile("" : "+r"(ino));
        sum += (uint64_t)khush_is_hidden_ino(266338402U, ino);
    }
    return sum;
}

static uint64_t bm_vfs_filldir_scoped_miss(uint64_t iters, void *ctx)
{
    (void)ctx;
    assert(khush_tid_set_dir_scope(7001U, "/data/data", 266338402U) == 1);
    uint64_t sum = 0;
    for (uint64_t i = 0; i < iters; i++) {
        uint64_t ino = 9000000ULL + (i & 255U);
        __asm__ volatile("" : "+r"(ino));
        sum += (uint64_t)khush_should_hide_filldir(10105U, 7001U, ino, "com.google.android.gms", 22);
    }
    khush_tid_clear_dir_scope(7001U);
    return sum;
}

static uint64_t bm_vfs_filldir_scoped_hit(uint64_t iters, void *ctx)
{
    (void)ctx;
    assert(khush_tid_set_dir_scope(7002U, "/data/data", 266338402U) == 1);
    uint64_t sum = 0;
    for (uint64_t i = 0; i < iters; i++) {
        uint64_t ino = 9000000ULL + (i & 255U);
        __asm__ volatile("" : "+r"(ino));
        sum += (uint64_t)khush_should_hide_filldir(10105U, 7002U, ino, "com.hidden.tool15", 17);
    }
    khush_tid_clear_dir_scope(7002U);
    return sum;
}

static uint64_t bm_vfs_filldir_unscoped_fast_reject(uint64_t iters, void *ctx)
{
    (void)ctx;
    uint64_t sum = 0;
    for (uint64_t i = 0; i < iters; i++) {
        uint32_t u = 10105U;
        __asm__ volatile("" : "+r"(u));
        sum += (uint64_t)khush_should_hide_filldir(u, 7003U, 12345ULL, "com.google.android.gms", 22);
    }
    return sum;
}

struct writev_bench_ctx {
    struct { uint64_t base; uint64_t len; } iov_miss[3];
    struct { uint64_t base; uint64_t len; } iov_hit[3];
};

static uint64_t bm_vfs_writev_idle_gate(uint64_t iters, void *vctx)
{
    struct writev_bench_ctx *c = (struct writev_bench_ctx *)vctx;
    uint64_t sum = 0;
    for (uint64_t i = 0; i < iters; i++) {
        long ret = 0;
        if (__builtin_expect(khush_gate_open(KHUSH_GATE_VFS_LOGV) && g_khush.log_suppress_total > 0, 0)) {
            sum += (uint64_t)khush_should_suppress_writev(10105U, c->iov_miss, 3, &ret);
        }
        __asm__ volatile("" : "+r"(sum));
    }
    return sum;
}

static uint64_t bm_vfs_writev_armed_miss(uint64_t iters, void *vctx)
{
    struct writev_bench_ctx *c = (struct writev_bench_ctx *)vctx;
    khush_arm_log_suppress(10105U);
    uint64_t sum = 0;
    for (uint64_t i = 0; i < iters; i++) {
        long ret = 0;
        sum += (uint64_t)khush_should_suppress_writev(10105U, c->iov_miss, 3, &ret);
    }
    long dummy = 0;
    for (int k = 0; k < 4; k++) khush_should_suppress_writev(10105U, c->iov_hit, 3, &dummy);
    return sum;
}

static uint64_t bm_vfs_writev_armed_hit(uint64_t iters, void *vctx)
{
    struct writev_bench_ctx *c = (struct writev_bench_ctx *)vctx;
    uint64_t sum = 0;
    for (uint64_t i = 0; i < iters; i++) {
        if ((i & 3U) == 0U) khush_arm_log_suppress(10105U);
        long ret = 0;
        sum += (uint64_t)khush_should_suppress_writev(10105U, c->iov_hit, 3, &ret);
    }
    return sum;
}

static uint64_t bm_policy_tx_full_reload(uint64_t iters, void *ctx)
{
    (void)ctx;
    uint64_t sum = 0;
    for (uint64_t it = 0; it < iters; it++) {
        khush_policy_tx_begin();
        for (uint32_t i = 0; i < 16U; i++) khush_policy_watch_add(10100U + i, KHUSH_PROFILE_STRICT);
        for (uint32_t i = 0; i < 32U; i++) khush_policy_hide_add(10300U + i, g_hidden_pkgs[i]);
        khush_policy_hidepath_add("/sdcard/MT2");
        khush_policy_hidepath_add("/sdcard/TWRP");
        khush_policy_hidepath_add("/sdcard/Magisk");
        khush_policy_hidepath_add("/sdcard/KernelSU");
        khush_policy_hidepath_add("/data/local/tmp/secret1");
        khush_policy_hidepath_add("/data/local/tmp/secret2");
        khush_policy_hidepath_add("/data/adb/modules");
        khush_policy_hidepath_add("/data/adb/ksu");
        for (uint32_t i = 0; i < 256U; i++) khush_policy_ino_add(266338402U, 500000ULL + i * 17ULL);
        khush_policy_set_counts(6, 2);
        khush_policy_tx_commit();
        sum += g_khush.pol_active;
    }
    return sum;
}

static uint64_t bm_policy_tx_commit_only(uint64_t iters, void *ctx)
{
    (void)ctx;
    uint32_t cur = g_khush.pol_active & 1U;
    memcpy(&g_khush.banks[cur ^ 1U], &g_khush.banks[cur], sizeof(struct khush_policy_bank));
    uint64_t sum = 0;
    for (uint64_t it = 0; it < iters; it++) {
        g_khush.tx_staging = 1;
        khush_policy_tx_commit();
        sum += g_khush.pol_active;
    }
    return sum;
}

static uint64_t bm_policy_single_watch_edit_non_tx(uint64_t iters, void *ctx)
{
    (void)ctx;
    uint64_t sum = 0;
    for (uint64_t it = 0; it < iters; it++) {
        sum += (uint64_t)khush_policy_watch_add(10100U, (it & 1U) ? KHUSH_PROFILE_STRICT : KHUSH_PROFILE_IPC_ONLY);
    }
    return sum;
}

static uint64_t bm_gate_closed_bypass(uint64_t iters, void *ctx)
{
    uint32_t bit = *(uint32_t *)ctx;
    uint64_t sum = 0;
    for (uint64_t i = 0; i < iters; i++) {
        sum += (uint64_t)khush_gate_open(bit);
        __asm__ volatile("" : "+r"(sum));
    }
    return sum;
}

static uint64_t bm_allowlist_uid_allow_hit(uint64_t iters, void *ctx)
{
    (void)ctx;
    uint32_t wf = KHUSH_PROFILE_STRICT | KHUSH_FLAG_ALLOWLIST;
    uint64_t sum = 0;
    for (uint64_t i = 0; i < iters; i++) {
        uint32_t tgt = 10400U + (uint32_t)(i & 127U);
        __asm__ volatile("" : "+r"(tgt));
        sum += (uint64_t)khush_is_uid_hidden_for(10105U, wf, tgt);
    }
    return sum;
}

static uint64_t bm_allowlist_uid_default_deny(uint64_t iters, void *ctx)
{
    (void)ctx;
    uint32_t wf = KHUSH_PROFILE_STRICT | KHUSH_FLAG_ALLOWLIST;
    uint64_t sum = 0;
    for (uint64_t i = 0; i < iters; i++) {
        uint32_t tgt = 10800U + (uint32_t)(i & 63U);
        __asm__ volatile("" : "+r"(tgt));
        sum += (uint64_t)khush_is_uid_hidden_for(10105U, wf, tgt);
    }
    return sum;
}

static uint64_t bm_allowlist_pkg_u16_allow_hit(uint64_t iters, void *ctx)
{
    (void)ctx;
    uint32_t wf = KHUSH_PROFILE_STRICT | KHUSH_FLAG_ALLOWLIST;
    uint64_t skey = khush_pkg_key_u8((const uint8_t *)"com.iso.watcher", 15);
    uint64_t sum = 0;
    for (uint64_t i = 0; i < iters; i++) {
        uint32_t len = g_benign_u16_len;
        __asm__ volatile("" : "+r"(len));
        sum += (uint64_t)khush_is_pkg_hidden_for_u16(wf, skey, g_benign_u16, len);
    }
    return sum;
}

static uint64_t bm_allowlist_pkg_u16_default_deny(uint64_t iters, void *ctx)
{
    (void)ctx;
    uint32_t wf = KHUSH_PROFILE_STRICT | KHUSH_FLAG_ALLOWLIST;
    uint64_t skey = khush_pkg_key_u8((const uint8_t *)"com.iso.watcher", 15);
    uint64_t sum = 0;
    for (uint64_t i = 0; i < iters; i++) {
        uint32_t len = g_other_u16_len;
        __asm__ volatile("" : "+r"(len));
        sum += (uint64_t)khush_is_pkg_hidden_for_u16(wf, skey, g_other_u16, len);
    }
    return sum;
}

static uint64_t bm_allowlist_path_check(uint64_t iters, void *ctx)
{
    const char *p = (const char *)ctx;
    uint32_t wf = KHUSH_PROFILE_STRICT | KHUSH_FLAG_ALLOWLIST;
    uint64_t sum = 0;
    for (uint64_t i = 0; i < iters; i++) {
        const char *q = p;
        __asm__ volatile("" : "+r"(q));
        sum += (uint64_t)khush_match_resolved_path_for(10105U, wf, q);
    }
    return sum;
}

static uint64_t bm_allowlist_ino_check(uint64_t iters, void *ctx)
{
    uint64_t ino0 = *(uint64_t *)ctx;
    uint32_t wf = KHUSH_PROFILE_STRICT | KHUSH_FLAG_ALLOWLIST;
    uint64_t sum = 0;
    for (uint64_t i = 0; i < iters; i++) {
        uint64_t ino = ino0;
        __asm__ volatile("" : "+r"(ino));
        sum += (uint64_t)khush_is_hidden_ino_for(10105U, wf, 266338402U, ino);
    }
    return sum;
}

static void write_json(const char *path, uint32_t g_empty, uint32_t g_ipc,
                       uint32_t g_std, uint32_t g_strict, uint32_t g_allow)
{
    FILE *fp = fopen(path, "w");
    assert(fp != NULL);
    fprintf(fp, "{\n");
    fprintf(fp, "  \"runs_per_benchmark\": %d,\n", BENCH_RUNS);
    fprintf(fp, "  \"clock\": \"CLOCK_MONOTONIC_RAW\",\n");
    fprintf(fp, "  \"struct_sizes_bytes\": {\n");
    fprintf(fp, "    \"khush_state\": %zu,\n", sizeof(struct khush_state));
    fprintf(fp, "    \"khush_policy_bank\": %zu,\n", sizeof(struct khush_policy_bank));
    fprintf(fp, "    \"khush_tid_slot\": %zu,\n", sizeof(struct khush_tid_slot));
    fprintf(fp, "    \"khush_patch_slot\": %zu,\n", sizeof(struct khush_patch_slot));
    fprintf(fp, "    \"tid_slots_array\": %zu,\n", sizeof(struct khush_tid_slot) * KHUSH_TID_SLOTS);
    fprintf(fp, "    \"exc_pool_array\": %zu,\n", sizeof(struct khush_exc_fix) * KHUSH_EXC_POOL_SLOTS);
    fprintf(fp, "    \"patch_pool_array\": %zu\n", sizeof(struct khush_patch_slot) * KHUSH_PATCH_POOL_SLOTS);
    fprintf(fp, "  },\n");
    fprintf(fp, "  \"fast_gate_masks\": {\n");
    fprintf(fp, "    \"empty\": %u,\n", g_empty);
    fprintf(fp, "    \"ipc_only\": %u,\n", g_ipc);
    fprintf(fp, "    \"standard\": %u,\n", g_std);
    fprintf(fp, "    \"strict\": %u,\n", g_strict);
    fprintf(fp, "    \"allowlist_strict\": %u\n", g_allow);
    fprintf(fp, "  },\n");
    fprintf(fp, "  \"benchmarks\": [\n");
    for (int i = 0; i < g_nresults; i++) {
        const struct bench_result *r = &g_results[i];
        fprintf(fp, "    {\n");
        fprintf(fp, "      \"group\": \"%s\",\n", r->group);
        fprintf(fp, "      \"name\": \"%s\",\n", r->name);
        fprintf(fp, "      \"iters_per_run\": %llu,\n", (unsigned long long)r->iters_per_run);
        fprintf(fp, "      \"median_ns_per_op\": %.3f,\n", r->median_ns);
        fprintf(fp, "      \"min_ns_per_op\": %.3f,\n", r->min_ns);
        fprintf(fp, "      \"max_ns_per_op\": %.3f,\n", r->max_ns);
        fprintf(fp, "      \"mops_per_sec\": %.4f,\n", r->mops);
        fprintf(fp, "      \"samples_ns\": [");
        for (int j = 0; j < BENCH_RUNS; j++) {
            fprintf(fp, "%.3f%s", r->samples_ns[j], (j + 1 < BENCH_RUNS) ? ", " : "");
        }
        fprintf(fp, "],\n");
        fprintf(fp, "      \"note\": \"%s\"\n", r->note);
        fprintf(fp, "    }%s\n", (i + 1 < g_nresults) ? "," : "");
    }
    fprintf(fp, "  ]\n");
    fprintf(fp, "}\n");
    fclose(fp);
}

int main(int argc, char **argv)
{
    const char *json_out = (argc > 1) ? argv[1] : NULL;

    cpu_set_t cpuset;
    CPU_ZERO(&cpuset);
    CPU_SET(0, &cpuset);
    (void)sched_setaffinity(0, sizeof(cpuset), &cpuset);

    printf("KHush v%s Microbenchmark Suite (median of %d runs, CLOCK_MONOTONIC_RAW)\n",
           KHUSH_VERSION, BENCH_RUNS);
    printf("sizeof(khush_state)=%zu  sizeof(khush_policy_bank)=%zu  sizeof(khush_tid_slot)=%zu  sizeof(khush_patch_slot)=%zu\n\n",
           sizeof(struct khush_state), sizeof(struct khush_policy_bank),
           sizeof(struct khush_tid_slot), sizeof(struct khush_patch_slot));

    init_policy_empty();
    uint32_t g_empty = g_khush.fast_gate;
    khush_policy_watch_add(10100U, KHUSH_PROFILE_IPC_ONLY);
    khush_policy_hide_add(10300U, "com.hidden.tool00");
    khush_policy_ino_add(266338402U, 500000ULL);
    uint32_t g_ipc = g_khush.fast_gate;
    khush_policy_watch_add(10100U, KHUSH_PROFILE_STANDARD);
    uint32_t g_std = g_khush.fast_gate;
    khush_policy_watch_add(10100U, KHUSH_PROFILE_STRICT);
    uint32_t g_strict = g_khush.fast_gate;
    khush_policy_watch_add(10100U, KHUSH_PROFILE_STRICT | KHUSH_FLAG_ALLOWLIST);
    uint32_t g_allow = g_khush.fast_gate;

    init_policy_empty();
    prepare_uid_sets();
    run_bench("hotpath1_empty", "nonwatch_sys_uid_get_watch_flags", 500000, 5000000,
              bm_watch_flags_nonwatched_sys, NULL, "uid<10000");
    run_bench("hotpath1_empty", "nonwatch_app_uid_get_watch_flags", 500000, 5000000,
              bm_watch_flags_nonwatched_app_mix, NULL, "64 app UIDs, bloom=0");
    run_bench("hotpath1_empty", "nonwatch_should_hide_path", 500000, 5000000,
              bm_should_hide_path_nonwatched, (void *)"/data/data/com.benign.app/files/x", "fast_gate=0");
    run_bench("hotpath1_empty", "nonwatch_should_hide_ino", 500000, 5000000,
              bm_should_hide_ino_nonwatched, NULL, "fast_gate=0");
    run_bench("hotpath1_empty", "nonwatch_should_hide_prio", 500000, 5000000,
              bm_should_hide_prio_nonwatched, NULL, "fast_gate=0");

    uint32_t gate_vfs_bit = KHUSH_GATE_VFS_PATH;
    run_bench("hotpath6_mode", "fast_gate_closed_vfs_bypass", 500000, 5000000,
              bm_gate_closed_bypass, &gate_vfs_bit, "empty/IPC_ONLY single-word check");

    init_policy_populated();
    prepare_uid_sets();

    run_bench("hotpath1_pop", "nonwatch_sys_uid_get_watch_flags", 500000, 5000000,
              bm_watch_flags_nonwatched_sys, NULL, "uid<10000");
    run_bench("hotpath1_pop", "nonwatch_app_uid_get_watch_flags_mix", 500000, 5000000,
              bm_watch_flags_nonwatched_app_mix, NULL, "64 nonwatch app UIDs (watch_ht)");
    run_bench("hotpath1_pop", "nonwatch_app_uid_get_watch_flags_bloom_fp", 200000, 2000000,
              bm_watch_flags_nonwatched_bloom_fp, NULL, "bloom64 FP -> O(1) watch_ht miss");
    run_bench("hotpath1_pop", "nonwatch_should_hide_path", 500000, 5000000,
              bm_should_hide_path_nonwatched, (void *)"/data/data/com.benign.app/files/x", "64 nonwatch app UIDs");
    run_bench("hotpath1_pop", "nonwatch_should_hide_ino", 500000, 5000000,
              bm_should_hide_ino_nonwatched, NULL, "64 nonwatch app UIDs");
    run_bench("hotpath1_pop", "nonwatch_should_hide_prio", 500000, 5000000,
              bm_should_hide_prio_nonwatched, NULL, "64 nonwatch app UIDs");

    run_bench("hotpath2_allow", "watched_get_watch_flags_hit", 200000, 2000000,
              bm_watched_get_flags_hit, NULL, "O(1) watch_ht lookup");
    run_bench("hotpath2_allow", "watched_is_hidden_uid_miss_mix", 200000, 2000000,
              bm_watched_is_hidden_uid_miss_mix, NULL, "O(1) hidden_appid_bits bitmap");
    run_bench("hotpath2_allow", "watched_is_hidden_utf16_miss", 100000, 1000000,
              bm_watched_is_hidden_utf16_miss, NULL, "O(1) hidden_ht hash lookup");
    run_bench("hotpath2_allow", "watched_is_hidden_utf8_miss", 100000, 1000000,
              bm_watched_is_hidden_utf8_miss, NULL, "O(1) hidden_ht hash lookup");
    run_bench("hotpath2_allow", "watched_path_miss_system_file", 100000, 500000,
              bm_watched_path_miss, (void *)"/system/framework/framework.jar", "ASCII canon fast path");
    run_bench("hotpath2_allow", "watched_path_miss_app_tree", 50000, 300000,
              bm_watched_path_miss, (void *)"/data/data/com.google.android.gms/files/db", "O(1) hidden_ht + 8 hidepaths");
    run_bench("hotpath2_allow", "watched_ino_miss_256_hidden_inos", 50000, 500000,
              bm_watched_ino_miss, NULL, "O(1) direct hidden_inos[2048]");

    struct parcel_writer pw;
    struct binder_tx_ctx tx_pkg_miss = { .code = 10, .uid = 10105U, .tid = 4001U };
    pw_init(&pw, tx_pkg_miss.parcel, sizeof(tx_pkg_miss.parcel));
    pw_iface_a11(&pw, "android.content.pm.IPackageManager");
    pw_str16(&pw, "com.google.android.gms");
    tx_pkg_miss.len = pw.pos;

    struct binder_tx_ctx tx_pkg_hit = { .code = 10, .uid = 10105U, .tid = 4002U };
    pw_init(&pw, tx_pkg_hit.parcel, sizeof(tx_pkg_hit.parcel));
    pw_iface_a11(&pw, "android.content.pm.IPackageManager");
    pw_str16(&pw, "com.hidden.tool15");
    tx_pkg_hit.len = pw.pos;

    struct binder_tx_ctx tx_intent_hit = { .code = 23, .uid = 10105U, .tid = 4003U };
    pw_init(&pw, tx_intent_hit.parcel, sizeof(tx_intent_hit.parcel));
    pw_iface_a11(&pw, "android.content.pm.IPackageManager");
    pw_u32(&pw, 1U);
    pw_str8(&pw, "android.intent.action.VIEW");
    pw_u32(&pw, 1U); pw_str8(&pw, "package:com.hidden.tool15");
    pw_str8(&pw, NULL); pw_str8(&pw, NULL);
    pw_u32(&pw, 0U); pw_u32(&pw, 0U);
    pw_str8(&pw, "com.hidden.tool15");
    pw_str16(&pw, "com.hidden.tool15");
    pw_str16(&pw, ".MainActivity");
    pw_u32(&pw, 0U);
    pw_u32(&pw, 1U); pw_str8(&pw, "android.intent.category.DEFAULT");
    tx_intent_hit.len = pw.pos;

    struct binder_tx_ctx tx_intent_launcher = { .code = 23, .uid = 10105U, .tid = 4004U };
    pw_init(&pw, tx_intent_launcher.parcel, sizeof(tx_intent_launcher.parcel));
    pw_iface_a11(&pw, "android.content.pm.IPackageManager");
    pw_u32(&pw, 1U);
    pw_str8(&pw, "android.intent.action.MAIN");
    pw_u32(&pw, 0U);
    pw_str8(&pw, NULL); pw_str8(&pw, NULL);
    pw_u32(&pw, 0U); pw_u32(&pw, 0U);
    pw_str8(&pw, NULL); pw_str16(&pw, NULL);
    pw_u32(&pw, 0U);
    pw_u32(&pw, 1U); pw_str8(&pw, "android.intent.category.LAUNCHER");
    tx_intent_launcher.len = pw.pos;

    run_bench("hotpath3_ipc", "binder_getPackageInfo_miss", 50000, 300000,
              bm_binder_plan_miss, &tx_pkg_miss, "plan_tx benign pkg");
    run_bench("hotpath3_ipc", "binder_getPackageInfo_hit_kbuf_patch", 20000, 200000,
              bm_binder_plan_and_kbuf_patch, &tx_pkg_hit, "plan_tx + apply_kbuf + clear");
    run_bench("hotpath3_ipc", "binder_intent_explicit_hit_kbuf_patch", 20000, 150000,
              bm_binder_plan_and_kbuf_patch, &tx_intent_hit, "parse Intent + 2 kbuf patches");
    run_bench("hotpath3_ipc", "binder_intent_implicit_launcher", 20000, 200000,
              bm_binder_plan_miss, &tx_intent_launcher, "parse MAIN+LAUNCHER Intent");

    struct slice_bench_ctx *sctx_pkg = calloc(1, sizeof(*sctx_pkg));
    assert(sctx_pkg != NULL);
    sctx_pkg->uid = 10105U;
    sctx_pkg->tid = 4010U;
    pw_init(&pw, sctx_pkg->req_parcel, sizeof(sctx_pkg->req_parcel));
    pw_iface_a11(&pw, "android.content.pm.IPackageManager");
    pw_u32(&pw, 0U); pw_u32(&pw, 0U); pw_u32(&pw, 0U);
    sctx_pkg->req_len = pw.pos;

    pw_init(&pw, sctx_pkg->tpl_reply, sizeof(sctx_pkg->tpl_reply));
    pw_u32(&pw, 0U); pw_u32(&pw, 1U); pw_u32(&pw, 64U);
    pw_str16(&pw, "android.content.pm.PackageInfo");
    for (int i = 0; i < 64; i++) {
        char pbuf[48];
        if ((i % 8) == 3) snprintf(pbuf, sizeof(pbuf), "com.hidden.tool%02d", i / 8);
        else snprintf(pbuf, sizeof(pbuf), "com.benign.app%02d", i);
        pw_pkginfo_item(&pw, pbuf, 16);
    }
    sctx_pkg->tpl_len = pw.pos;
    for (int i = 0; i < SLICE_RING; i++) sctx_pkg->ring[i] = malloc(sctx_pkg->tpl_len);
    char snote[96];
    snprintf(snote, sizeof(snote), "64 PackageInfo (%uB), 8 excised", sctx_pkg->tpl_len);
    run_slice_bench("binder_slice_64_pkginfo_excise8", sctx_pkg, 8, snote);

    struct slice_bench_ctx *sctx_app = calloc(1, sizeof(*sctx_app));
    assert(sctx_app != NULL);
    sctx_app->uid = 10105U;
    sctx_app->tid = 4011U;
    memcpy(sctx_app->req_parcel, sctx_pkg->req_parcel, sctx_pkg->req_len);
    sctx_app->req_len = sctx_pkg->req_len;

    pw_init(&pw, sctx_app->tpl_reply, sizeof(sctx_app->tpl_reply));
    pw_u32(&pw, 0U); pw_u32(&pw, 1U); pw_u32(&pw, 64U);
    pw_str16(&pw, "android.content.pm.ApplicationInfo");
    for (int i = 0; i < 64; i++) {
        char pbuf[48];
        if ((i % 8) == 3) snprintf(pbuf, sizeof(pbuf), "com.hidden.tool%02d", i / 8);
        else snprintf(pbuf, sizeof(pbuf), "com.benign.app%02d", i);
        pw_appinfo_item(&pw, pbuf, 16);
    }
    sctx_app->tpl_len = pw.pos;
    for (int i = 0; i < SLICE_RING; i++) sctx_app->ring[i] = malloc(sctx_app->tpl_len);
    snprintf(snote, sizeof(snote), "64 ApplicationInfo (%uB), 8 excised", sctx_app->tpl_len);
    run_slice_bench("binder_slice_64_appinfo_excise8", sctx_app, 12, snote);

    run_bench("hotpath4_vfs", "vfs_canonicalize_path_only", 100000, 1000000,
              bm_vfs_canonicalize_only, (void *)"/data/app/~~aBc123==/com.hidden.tool15-XyZ==/base.apk",
              "pure-ASCII fast path");
    run_bench("hotpath4_vfs", "vfs_cwalk_match_data_app_hit", 50000, 500000,
              bm_vfs_cwalk_match, (void *)"/data/app/~~aBc123==/com.hidden.tool15-XyZ==/base.apk",
              "O(1) hidden_ht early-exit");
    run_bench("hotpath4_vfs", "vfs_cwalk_match_sdcard_hit", 50000, 500000,
              bm_vfs_cwalk_match, (void *)"/storage/emulated/0/Android/data/com.hidden.tool15/files",
              "ext storage alias + O(1) hidden_ht");
    run_bench("hotpath4_vfs", "vfs_cwalk_match_benign_app_miss", 50000, 500000,
              bm_vfs_cwalk_match, (void *)"/data/data/com.google.android.gms/databases/main.db",
              "O(1) hidden_ht + 8 hidepaths");
    run_bench("hotpath4_vfs", "vfs_ino_lookup_hit_256", 50000, 500000,
              bm_vfs_ino_hit, NULL, "O(1) direct hidden_inos[2048] hit");
    run_bench("hotpath4_vfs", "vfs_ino_lookup_miss_256", 50000, 500000,
              bm_vfs_ino_miss, NULL, "O(1) direct hidden_inos[2048] miss");
    run_bench("hotpath4_vfs", "vfs_filldir64_unscoped_fast_reject", 500000, 5000000,
              bm_vfs_filldir_unscoped_fast_reject, NULL, "active_dir_scopes==0");
    run_bench("hotpath4_vfs", "vfs_filldir64_scoped_miss", 50000, 300000,
              bm_vfs_filldir_scoped_miss, NULL, "/data/data benign entry");
    run_bench("hotpath4_vfs", "vfs_filldir64_scoped_hit", 50000, 300000,
              bm_vfs_filldir_scoped_hit, NULL, "/data/data hidden entry");

    static const char wv_p0 = 5;
    static const char wv_tag_miss[] = "ActivityManager";
    static const char wv_tag_hit[]  = "ParceledListSlice";
    static const char wv_msg[]      = "Failure retrieving array";
    struct writev_bench_ctx wctx = {
        .iov_miss = {
            { (uint64_t)(uintptr_t)&wv_p0, 1 },
            { (uint64_t)(uintptr_t)wv_tag_miss, sizeof(wv_tag_miss) - 1 },
            { (uint64_t)(uintptr_t)wv_msg, sizeof(wv_msg) - 1 },
        },
        .iov_hit = {
            { (uint64_t)(uintptr_t)&wv_p0, 1 },
            { (uint64_t)(uintptr_t)wv_tag_hit, sizeof(wv_tag_hit) - 1 },
            { (uint64_t)(uintptr_t)wv_msg, sizeof(wv_msg) - 1 },
        },
    };
    run_bench("hotpath4_vfs", "vfs_writev_idle_fast_gate", 500000, 5000000,
              bm_vfs_writev_idle_gate, &wctx, "log_suppress_total==0");
    run_bench("hotpath4_vfs", "vfs_writev_armed_miss", 50000, 500000,
              bm_vfs_writev_armed_miss, &wctx, "armed UID, non-PLS tag");
    run_bench("hotpath4_vfs", "vfs_writev_armed_hit", 50000, 500000,
              bm_vfs_writev_armed_hit, &wctx, "armed UID, ParceledListSlice tag");

    run_bench("hotpath5_pol", "policy_tx_commit_bank_swap_only", 5000, 50000,
              bm_policy_tx_commit_only, NULL, "rebuild O(1) tables + atomic flip");
    run_bench("hotpath5_pol", "policy_tx_full_reload_16w_32h_256i", 100, 1000,
              bm_policy_tx_full_reload, NULL, "tx_begin + adds + tx_commit");
    run_bench("hotpath5_pol", "policy_single_watch_edit_non_tx", 200, 2000,
              bm_policy_single_watch_edit_non_tx, NULL, "word-aligned bank copy + publish");

    init_policy_allowlist();
    run_bench("hotpath6_mode", "allowlist_uid_allow_hit", 200000, 2000000,
              bm_allowlist_uid_allow_hit, NULL, "O(1) allow_appid_bits hit");
    run_bench("hotpath6_mode", "allowlist_uid_default_deny", 200000, 2000000,
              bm_allowlist_uid_default_deny, NULL, "O(1) default-deny user UID");
    run_bench("hotpath6_mode", "allowlist_pkg_u16_allow_hit", 100000, 1000000,
              bm_allowlist_pkg_u16_allow_hit, NULL, "O(1) allow_hashes[1024] hit (GMS)");
    run_bench("hotpath6_mode", "allowlist_pkg_u16_default_deny", 100000, 1000000,
              bm_allowlist_pkg_u16_default_deny, NULL, "O(1) default-deny user pkg");
    run_bench("hotpath6_mode", "allowlist_path_trichrome_stem_allow", 50000, 500000,
              bm_allowlist_path_check,
              (void *)"/data/app/~~abc==/com.google.android.trichromelibrary_677807433-xyz==/base.apk",
              "/data/app _<ver> stem allow");
    run_bench("hotpath6_mode", "allowlist_path_userapp_default_deny", 50000, 500000,
              bm_allowlist_path_check, (void *)"/data/data/com.thirdparty.app15/files/db",
              "default-deny other user app path");
    uint64_t ino_self = 500000ULL + 128ULL * 17ULL;
    uint64_t ino_other = 500000ULL + 129ULL * 17ULL;
    run_bench("hotpath6_mode", "allowlist_ino_iso_only_self_allow", 100000, 1000000,
              bm_allowlist_ino_check, &ino_self, "iso_only owner==self -> allow");
    run_bench("hotpath6_mode", "allowlist_ino_iso_only_other_deny", 100000, 1000000,
              bm_allowlist_ino_check, &ino_other, "iso_only owner!=self -> hide");

    if (json_out) {
        write_json(json_out, g_empty, g_ipc, g_std, g_strict, g_allow);
        printf("\nSaved JSON results to %s (sink=%llu)\n", json_out, (unsigned long long)g_sink);
    }

    for (int i = 0; i < SLICE_RING; i++) {
        free(sctx_pkg->ring[i]);
        free(sctx_app->ring[i]);
    }
    free(sctx_pkg);
    free(sctx_app);
    return 0;
}
