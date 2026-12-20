/* SPDX-License-Identifier: GPL-2.0-or-later */
#ifdef KHUSH_KBUILD
#include <linux/types.h>
#include <linux/stddef.h>
#include <linux/compiler.h>
#include <linux/module.h>
#include <linux/version.h>
#include <linux/kprobes.h>
#include <linux/spinlock.h>
#include <linux/sched.h>
#include <linux/cred.h>
#include <linux/fs.h>
#include <linux/fs_struct.h>
#include <linux/uaccess.h>
#include <linux/workqueue.h>
#ifndef __nocfi
#define __nocfi
#endif
#define KHUSH_NOCFI noinline __nocfi
#define khush_pt_regs            pt_regs
#define khush_kprobe             kprobe
#define khush_kretprobe          kretprobe
#define khush_kretprobe_instance kretprobe_instance
#define khush_spinlock_t         spinlock_t
#else
#include <stdint.h>
#include <stddef.h>
#define KHUSH_NOCFI inline
#endif

#include "../core/core.h"
#include "../core/uapi.h"
#include "../core/arm64_ro_write.h"
#include "../core/kruntime.h"

#define ENOENT_VAL        2
#define ESRCH_VAL         3
#define KHUSH_AT_FDCWD    (-100)
#define KHUSH_PRCTL_MAGIC 0x4B485331U

#ifndef KHUSH_VERMAGIC
#define KHUSH_VERMAGIC "5.10.0-android12-9-00000-g000000000000 SMP preempt mod_unload modversions aarch64"
#endif

#ifdef KHUSH_KBUILD
_Static_assert(sizeof(spinlock_t) <= sizeof(khush_lock_t), "spinlock_t size");
#else
struct khush_pt_regs {
    uint64_t regs[31];
    uint64_t sp;
    uint64_t pc;
    uint64_t pstate;
};

struct khush_kprobe {
    uint8_t     pad0[0x28];
    void       *addr;
    const char *symbol_name;
    uint32_t    offset;
    uint32_t    pad1;
    int       (*pre_handler)(struct khush_kprobe *, struct khush_pt_regs *);
    void      (*post_handler)(struct khush_kprobe *, struct khush_pt_regs *, unsigned long);
    int       (*fault_handler)(struct khush_kprobe *, struct khush_pt_regs *, int);
    uint8_t     tail[0x88 - 0x58];
};
_Static_assert(sizeof(struct khush_kprobe) == 0x88, "kprobe size");

struct khush_kretprobe;
struct khush_kretprobe_instance {
    uint8_t                 link[0x10];
    struct khush_kretprobe *rp;
    void                   *ret_addr;
    void                   *task;
    void                   *fp;
    uint8_t                 data[];
};

struct khush_kretprobe {
    struct khush_kprobe kp;
    int               (*handler)(struct khush_kretprobe_instance *, struct khush_pt_regs *);
    int               (*entry_handler)(struct khush_kretprobe_instance *, struct khush_pt_regs *);
    int                 maxactive;
    int                 nmissed;
    size_t              data_size;
    void               *free_instances;
    uint32_t            lock;
    uint32_t            pad_end;
};
_Static_assert(sizeof(struct khush_kretprobe) == 0xb8, "kretprobe size");

typedef struct { uint32_t val; } khush_spinlock_t;
_Static_assert(sizeof(khush_spinlock_t) <= sizeof(khush_lock_t), "lock size");

extern int           register_kprobe(struct khush_kprobe *p);
extern void          unregister_kprobe(struct khush_kprobe *p);
extern int           register_kretprobe(struct khush_kretprobe *rp);
extern void          unregister_kretprobe(struct khush_kretprobe *rp);
extern unsigned long _raw_spin_lock_irqsave(khush_spinlock_t *lock);
extern void          _raw_spin_unlock_irqrestore(khush_spinlock_t *lock, unsigned long flags);
#endif

typedef long (*copy_from_user_nofault_t)(void *dst, const void *src, size_t size);
typedef long (*copy_to_user_nofault_t)(void *dst, const void *src, size_t size);
typedef unsigned long (*std_copy_from_user_t)(void *to, const void *from, unsigned long n);
typedef unsigned long (*std_copy_to_user_t)(void *to, const void *from, unsigned long n);
typedef long (*strncpy_from_user_nofault_t)(char *dst, const void *src, long count);
typedef long (*sys_getuid_t)(const struct khush_pt_regs *regs);
typedef long (*sys_gettid_t)(const struct khush_pt_regs *regs);
typedef int  (*binder_copy_to_t)(void *alloc, void *buffer, uint64_t off, void *src, size_t bytes);

static copy_from_user_nofault_t    g_fn_cfu;
static copy_to_user_nofault_t      g_fn_ctu;
static std_copy_from_user_t        g_fn_cfu_std;
static std_copy_to_user_t          g_fn_ctu_std;
#ifdef KHUSH_KBUILD
static std_copy_from_user_t        g_fn_arch_cfu;
static std_copy_to_user_t          g_fn_arch_ctu;
#endif
static strncpy_from_user_nofault_t g_fn_scfu;
static khush_d_path_fn_t           g_fn_d_path;
static khush_fget_fn_t             g_fn_fget;
static khush_fput_fn_t             g_fn_fput;
static binder_copy_to_t            g_fn_binder_copy_to;
static struct khush_ro_writer      g_ro;
static struct khush_vfs_calib      g_calib;
static struct khush_kver_info      g_kver;
static int                         g_syscall_wrapper;

#ifndef KHUSH_KBUILD
static sys_getuid_t                g_fn_getuid;
static sys_gettid_t                g_fn_gettid;

struct khush_task_calib {
    int ready;
    int off_task_pid;
    int off_task_cred;
    int off_cred_uid;
};
static struct khush_task_calib g_tcalib;
#else
typedef int (*kprobe_ctrl_fn_t)(struct khush_kprobe *kp);
static kprobe_ctrl_fn_t g_fn_enable_kp;
static kprobe_ctrl_fn_t g_fn_disable_kp;
static int              g_dyn_enabled;
static volatile int     g_lkm_exiting;
static volatile uint32_t g_probe_want_gen;
static volatile uint32_t g_probe_done_gen;

struct khush_dyn_probe {
    struct khush_kprobe *kp;
    uint32_t             gate_bit;
    uint8_t              armed;
};
static struct khush_dyn_probe g_dyn_probes[24];
static int                    g_dyn_count;

static KHUSH_NOCFI int call_kp_ctrl(kprobe_ctrl_fn_t fn, struct khush_kprobe *kp)
{
    return fn ? fn(kp) : -1;
}

static void khush_probe_sync_work(struct work_struct *w)
{
    (void)w;
    for (;;) {
        uint32_t gen = __atomic_load_n(&g_probe_want_gen, __ATOMIC_ACQUIRE);
        uint32_t want = __atomic_load_n(&g_khush.fast_gate, __ATOMIC_ACQUIRE);
        int exiting = __atomic_load_n(&g_lkm_exiting, __ATOMIC_ACQUIRE);
        uint32_t armed_mask = 0U;
        for (int i = 0; i < g_dyn_count; i++) {
            int want_on = (!exiting) && ((want & g_dyn_probes[i].gate_bit) != 0U);
            if (want_on && !g_dyn_probes[i].armed) {
                if (call_kp_ctrl(g_fn_enable_kp, g_dyn_probes[i].kp) == 0)
                    g_dyn_probes[i].armed = 1;
            } else if (!want_on && g_dyn_probes[i].armed) {
                if (call_kp_ctrl(g_fn_disable_kp, g_dyn_probes[i].kp) == 0)
                    g_dyn_probes[i].armed = 0;
            }
            if (g_dyn_probes[i].armed) armed_mask |= (want & g_dyn_probes[i].gate_bit);
        }
        __atomic_store_n(&g_khush.probes_armed, armed_mask, __ATOMIC_RELEASE);
        __atomic_store_n(&g_probe_done_gen, gen, __ATOMIC_RELEASE);
        if (__atomic_load_n(&g_probe_want_gen, __ATOMIC_ACQUIRE) == gen) break;
    }
}

static DECLARE_WORK(g_probe_work, khush_probe_sync_work);

void khush_os_on_gate_change(uint32_t new_gate)
{
    (void)new_gate;
    if (!g_dyn_enabled || __atomic_load_n(&g_lkm_exiting, __ATOMIC_ACQUIRE)) return;
    __atomic_add_fetch(&g_probe_want_gen, 1U, __ATOMIC_ACQ_REL);
    (void)schedule_work(&g_probe_work);
}

int khush_os_probes_synced(void)
{
    if (!g_dyn_enabled) return 1;
    uint32_t want = __atomic_load_n(&g_probe_want_gen, __ATOMIC_ACQUIRE);
    uint32_t done = __atomic_load_n(&g_probe_done_gen, __ATOMIC_ACQUIRE);
    return done == want;
}

static void dyn_track_probe(struct khush_kprobe *kp, uint32_t gate_bit)
{
    if (g_dyn_count < (int)(sizeof(g_dyn_probes) / sizeof(g_dyn_probes[0]))) {
        g_dyn_probes[g_dyn_count].kp = kp;
        g_dyn_probes[g_dyn_count].gate_bit = gate_bit;
        g_dyn_probes[g_dyn_count].armed = g_dyn_enabled ? 0 : 1;
        g_dyn_count++;
    }
}
#endif

static KHUSH_NOCFI long call_scfu(char *dst, const void *src, long count)
{
    return g_fn_scfu ? g_fn_scfu(dst, src, count) : -1L;
}

static KHUSH_NOCFI int call_binder_copy_to(void *alloc, void *buffer, uint64_t off,
                                           void *src, size_t bytes)
{
    return g_fn_binder_copy_to ? g_fn_binder_copy_to(alloc, buffer, off, src, bytes) : -1;
}

unsigned long khush_os_lock(khush_lock_t *l)
{
#ifdef KHUSH_KBUILD
    unsigned long flags;
    spin_lock_irqsave((spinlock_t *)l, flags);
    return flags;
#else
    return _raw_spin_lock_irqsave((khush_spinlock_t *)l);
#endif
}

void khush_os_unlock(khush_lock_t *l, unsigned long flags)
{
#ifdef KHUSH_KBUILD
    spin_unlock_irqrestore((spinlock_t *)l, flags);
#else
    _raw_spin_unlock_irqrestore((khush_spinlock_t *)l, flags);
#endif
}

#ifdef KHUSH_KBUILD
noinline __nocfi
#endif
int khush_os_copy_from_user(void *dst, const void *uaddr, size_t n)
{
    if (!dst || !uaddr || n == 0) return -1;
    if (g_fn_cfu) {
        if (g_fn_cfu(dst, uaddr, n) == 0) return 0;
        uint64_t raw = (uint64_t)(uintptr_t)uaddr;
        if ((raw >> 56) != 0ULL && khush_is_valid_uptr(uaddr, n)) {
            const void *untag = (const void *)(uintptr_t)(raw & 0x00FFFFFFFFFFFFFFULL);
            if (g_fn_cfu(dst, untag, n) == 0) return 0;
#ifdef KHUSH_KBUILD
            if (g_fn_arch_cfu) {
                pagefault_disable();
                unsigned long rem = g_fn_arch_cfu(dst,
                                                  (const void *)(uintptr_t)(raw & ~(1ULL << 55)),
                                                  (unsigned long)n);
                pagefault_enable();
                if (rem == 0UL) return 0;
            }
#endif
        }
        return -1;
    }
    if (g_fn_cfu_std && khush_is_valid_uptr(uaddr, n))
        return g_fn_cfu_std(dst, uaddr, (unsigned long)n) == 0UL ? 0 : -1;
    return -1;
}

#ifdef KHUSH_KBUILD
noinline __nocfi
#endif
int khush_os_copy_to_user(void *uaddr, const void *src, size_t n)
{
    if (!uaddr || !src || n == 0) return -1;
    if (g_fn_ctu) {
        if (g_fn_ctu(uaddr, src, n) == 0) return 0;
        uint64_t raw = (uint64_t)(uintptr_t)uaddr;
        if ((raw >> 56) != 0ULL && khush_is_valid_uptr(uaddr, n)) {
            void *untag = (void *)(uintptr_t)(raw & 0x00FFFFFFFFFFFFFFULL);
            if (g_fn_ctu(untag, src, n) == 0) return 0;
#ifdef KHUSH_KBUILD
            if (g_fn_arch_ctu) {
                pagefault_disable();
                unsigned long rem = g_fn_arch_ctu((void *)(uintptr_t)(raw & ~(1ULL << 55)),
                                                  src, (unsigned long)n);
                pagefault_enable();
                if (rem == 0UL) return 0;
            }
#endif
        }
        return -1;
    }
    if (g_fn_ctu_std && khush_is_valid_uptr(uaddr, n))
        return g_fn_ctu_std(uaddr, src, (unsigned long)n) == 0UL ? 0 : -1;
    return -1;
}

int khush_os_write_ro_user(void *uaddr, const void *orig, const void *patch, size_t n)
{
    return khush_arm64_write_ro_user(&g_ro, uaddr, orig, patch, n);
}

int khush_os_binder_copy_to(void *alloc, void *buffer, uint64_t off, const void *src, size_t n)
{
    if (!g_fn_binder_copy_to || !alloc || !buffer || !src || n == 0) return -1;
    return call_binder_copy_to(alloc, buffer, off, (void *)src, n);
}

const char *khush_os_backend_name(void)
{
    return "lkm";
}

#ifndef KHUSH_KBUILD
static inline uint64_t read_sp_el0(void)
{
    uint64_t t = 0;
    __asm__ volatile("mrs %0, sp_el0" : "=r"(t));
    return t;
}
#endif

static inline uint32_t cur_uid(void)
{
#ifdef KHUSH_KBUILD
    return (uint32_t)current_uid().val;
#else
    if (__builtin_expect(g_tcalib.ready, 1)) {
        uint64_t task = read_sp_el0();
        uint64_t cred = *(const uint64_t *)(uintptr_t)(task + (uint64_t)g_tcalib.off_task_cred);
        if (__builtin_expect(cred >= 0xffff000000000000ULL, 1))
            return *(const uint32_t *)(uintptr_t)(cred + (uint64_t)g_tcalib.off_cred_uid);
    }
    return g_fn_getuid ? (uint32_t)g_fn_getuid(NULL) : 0U;
#endif
}

static inline uint32_t cur_tid(void)
{
#ifdef KHUSH_KBUILD
    return (uint32_t)task_pid_nr(current);
#else
    if (__builtin_expect(g_tcalib.ready, 1)) {
        uint64_t task = read_sp_el0();
        return *(const uint32_t *)(uintptr_t)(task + (uint64_t)g_tcalib.off_task_pid);
    }
    return g_fn_gettid ? (uint32_t)g_fn_gettid(NULL) : 0U;
#endif
}

static inline const struct khush_pt_regs *syscall_arg_regs(const struct khush_pt_regs *regs)
{
    return g_syscall_wrapper ? (const struct khush_pt_regs *)regs->regs[0] : regs;
}

static inline int kprobe_skip(struct khush_pt_regs *regs, long ret)
{
    regs->regs[0] = (uint64_t)ret;
    regs->pstate &= ~(3ULL << 10);
    regs->pc = regs->regs[30];
    return 1;
}

static long read_ustr_cmd(char *dst, size_t cap, const void *usrc)
{
    if (!dst || !usrc || cap < 2) return -1;
    if (g_fn_scfu) {
        long r = call_scfu(dst, usrc, (long)cap);
        if (r >= 0) return r;
        uint64_t raw = (uint64_t)(uintptr_t)usrc;
        if ((raw >> 56) != 0ULL && khush_is_valid_uptr(usrc, 1)) {
            r = call_scfu(dst, (const void *)(uintptr_t)(raw & 0x00FFFFFFFFFFFFFFULL), (long)cap);
            if (r >= 0) return r;
        }
    }
    size_t pg_sz = (g_ro.page_size >= 4096ULL) ? (size_t)g_ro.page_size : 4096U;
    size_t pg_mask = pg_sz - 1U;
    size_t off = 0;
    while (off + 1 < cap) {
        size_t page_rem = pg_sz - (size_t)(((uintptr_t)usrc + off) & pg_mask);
        size_t chunk = cap - 1 - off;
        if (chunk > 16U) chunk = 16U;
        if (chunk > page_rem) chunk = page_rem;
        if (khush_os_copy_from_user(dst + off, (const uint8_t *)usrc + off, chunk) != 0)
            return -1;
        for (size_t i = 0; i < chunk; i++) {
            if (dst[off + i] == '\0') return (long)(off + i + 1);
        }
        off += chunk;
    }
    dst[cap - 1] = '\0';
    return (long)cap;
}

struct copy_ctx {
    void    *alloc;
    void    *buffer;
    uint64_t buf_off;
    uint64_t bytes;
};

struct getdents_ctx {
    uint64_t ubuf;
    uint64_t self_key;
    uint32_t fd;
    uint32_t uid;
    uint32_t wflags;
};

struct filp_open_ctx {
    uint32_t uid;
    uint32_t wflags;
    uint8_t  pre_hide;
};

static int btx_entry(struct khush_kretprobe_instance *ri, struct khush_pt_regs *regs)
{
    if (__builtin_expect(!khush_gate_open(KHUSH_GATE_BINDER), 1)) return 1;
    if (__builtin_expect((int)(long)regs->regs[3] != 0, 0)) return 1;
    uint32_t uid = cur_uid();
    if (__builtin_expect(!khush_fast_watch_possible(uid), 1)) return 1;

    uint64_t tr_kptr = regs->regs[2];
    if (!khush_is_valid_kptr(tr_kptr) || !g_ro.cfk) return 1;

    struct khush_binder_tx_data tr;
    if (khush_ro_call_cfk(g_ro.cfk, &tr, (const void *)(uintptr_t)tr_kptr, sizeof(tr)) != 0)
        return 1;

    uint32_t tid = cur_tid();
    int dead_target = 0;
    if (!khush_binder_plan_tx(uid, tid, &tr, &dead_target)) return 1;

    if (dead_target && g_ro.ctk) {
        uint64_t dead = 0x7FFFFFFFULL;
        (void)khush_ro_call_ctk(g_ro.ctk, (void *)(uintptr_t)tr_kptr, &dead, sizeof(dead));
        return 1;
    }

    if (!khush_binder_tid_has_patches(tid)) return 1;
    khush_memcpy(ri->data, &tid, sizeof(tid));
    return 0;
}

static int btx_ret(struct khush_kretprobe_instance *ri, struct khush_pt_regs *regs)
{
    (void)regs;
    uint32_t tid = 0;
    khush_memcpy(&tid, ri->data, sizeof(tid));
    khush_binder_clear_kbuf_patches(tid);
    return 0;
}

static int bcopy_entry(struct khush_kretprobe_instance *ri, struct khush_pt_regs *regs)
{
    if (__builtin_expect(!khush_has_armed_patches(), 1)) return 1;
    uint32_t tid = cur_tid();
    if (!khush_binder_tid_has_patches(tid)) return 1;

    struct copy_ctx c;
    c.alloc   = (void *)(uintptr_t)regs->regs[0];
    c.buffer  = (void *)(uintptr_t)regs->regs[1];
    c.buf_off = regs->regs[2];
    c.bytes   = regs->regs[4];
    khush_memcpy(ri->data, &c, sizeof(c));
    return 0;
}

static int bcopy_ret(struct khush_kretprobe_instance *ri, struct khush_pt_regs *regs)
{
    if ((long)regs->regs[0] != 0) return 0;
    struct copy_ctx c;
    khush_memcpy(&c, ri->data, sizeof(c));
    khush_binder_apply_kbuf_patches(cur_tid(), c.alloc, c.buffer, c.buf_off, c.bytes);
    return 0;
}

static int bioctl_entry_common(struct khush_kretprobe_instance *ri, struct khush_pt_regs *regs,
                               int is_rust)
{
    if (__builtin_expect(!khush_gate_open(KHUSH_GATE_BINDER), 1)) return 1;
    uint32_t cmd = (uint32_t)regs->regs[1];
    if (cmd != KHUSH_BINDER_WRITE_READ && cmd != KHUSH_BINDER_WRITE_READ32) return 1;
    uint32_t uid = cur_uid();
    if (__builtin_expect(!khush_fast_watch_possible(uid), 1)) return 1;

    struct khush_ioctl_ctx ctx;
    if (!khush_binder_on_ioctl_enter_ex(uid, cur_tid(), (const void *)regs->regs[2],
                                        (cmd == KHUSH_BINDER_WRITE_READ32), is_rust, &ctx))
        return 1;

    khush_memcpy(ri->data, &ctx, sizeof(ctx));
    return 0;
}

static int bioctl_entry(struct khush_kretprobe_instance *ri, struct khush_pt_regs *regs)
{
    return bioctl_entry_common(ri, regs, 0);
}

static int rbioctl_entry(struct khush_kretprobe_instance *ri, struct khush_pt_regs *regs)
{
    return bioctl_entry_common(ri, regs, 1);
}

static int ioctl_ret(struct khush_kretprobe_instance *ri, struct khush_pt_regs *regs)
{
    (void)regs;
    struct khush_ioctl_ctx ctx;
    khush_memcpy(&ctx, ri->data, sizeof(ctx));
    khush_binder_on_ioctl_exit(cur_uid(), &ctx);
    return 0;
}

static __attribute__((__noinline__)) int
resolve_fd_or_cwd_dir(int dfd, char *dbuf, size_t dbuf_cap, char **res_out)
{
    *res_out = NULL;
    if (!g_fn_d_path || !g_ro.cfk || !g_calib.ready) return 0;

    if (dfd == KHUSH_AT_FDCWD) {
#ifdef KHUSH_KBUILD
        struct fs_struct *fs = NULL;
        if (khush_ro_call_cfk(g_ro.cfk, &fs, &current->fs, sizeof(fs)) != 0 ||
            !khush_is_valid_kptr((uint64_t)(uintptr_t)fs))
            return 0;
        struct path pwd;
        if (khush_ro_call_cfk(g_ro.cfk, &pwd, &fs->pwd, sizeof(pwd)) != 0 ||
            !khush_is_valid_kptr((uint64_t)(uintptr_t)pwd.mnt) ||
            !khush_is_valid_kptr((uint64_t)(uintptr_t)pwd.dentry))
            return 0;
        char *r = khush_rt_call_d_path(g_fn_d_path, &pwd, dbuf, (int)dbuf_cap);
        if (!r || khush_is_err_ptr(r) || r < dbuf || r >= dbuf + dbuf_cap) return 0;
        *res_out = r;
        return 1;
#else
        (void)dbuf; (void)dbuf_cap;
        return 0;
#endif
    }

    if (dfd < 0 || !g_fn_fget || !g_fn_fput) return 0;
    void *f = khush_rt_call_fget(g_fn_fget, (unsigned int)dfd);
    if (!f) return 0;
    uint64_t fptr = (uint64_t)(uintptr_t)f;
    uint64_t paddr = fptr + (uint64_t)g_calib.off_file_path;
    uint64_t pair[2];
    int ok = 0;
    if (khush_ro_call_cfk(g_ro.cfk, pair, (const void *)(uintptr_t)paddr, sizeof(pair)) == 0 &&
        khush_is_valid_kptr(pair[0]) && khush_is_valid_kptr(pair[1])) {
        char *r = khush_rt_call_d_path(g_fn_d_path, (const void *)(uintptr_t)paddr,
                                       dbuf, (int)dbuf_cap);
        if (r && !khush_is_err_ptr(r) && r >= dbuf && r < dbuf + dbuf_cap) {
            *res_out = r;
            ok = 1;
        }
    }
    khush_rt_call_fput(g_fn_fput, f);
    return ok;
}

static __attribute__((__noinline__)) int
vfs_match_dfd_path(uint32_t uid, uint32_t wflags, int dfd, const char *path_str)
{
    if (!path_str || !path_str[0]) return 0;

    if (path_str[0] == '/') {
        if (khush_match_resolved_path_for(uid, wflags, path_str)) {
            __sync_fetch_and_add(&g_khush.stats.vfs_filtered, 1);
            KHUSH_TRACE(KHUSH_TEV_VFS, KHUSH_TACT_HIDE, uid, wflags, 0U, path_str, 0U);
            return 1;
        }
        return 0;
    }

    char dbuf[256];
    char *dir = NULL;
    if (!resolve_fd_or_cwd_dir(dfd, dbuf, sizeof(dbuf), &dir) || !dir || dir[0] != '/')
        return 0;

    char full[512];
    size_t dlen = khush_strlen(dir);
    size_t ulen = khush_strlen(path_str);
    if (dlen + 1U + ulen >= sizeof(full)) return 0;
    khush_memcpy(full, dir, dlen);
    size_t pos = dlen;
    if (pos == 0U || full[pos - 1U] != '/') full[pos++] = '/';
    khush_memcpy(full + pos, path_str, ulen);
    full[pos + ulen] = '\0';

    if (khush_match_resolved_path_for(uid, wflags, full)) {
        __sync_fetch_and_add(&g_khush.stats.vfs_filtered, 1);
        KHUSH_TRACE(KHUSH_TEV_VFS, KHUSH_TACT_HIDE, uid, wflags, 1U, full, 0U);
        return 1;
    }
    return 0;
}

/*
 * Check kernel struct filename->name (already copied by getname(), immune to
 * cold user page -EFAULT) and poison it in place to "/\x01/\x02" when hidden.
 * Returns: 0 = not hidden, 1 = hidden & poisoned, 2 = hidden (poison failed).
 */
static __attribute__((__noinline__)) int
vfs_poison_kfilename(uint32_t uid, uint32_t wflags, int dfd, uint64_t fname_ptr)
{
    if (!g_ro.cfk || !khush_is_valid_kptr(fname_ptr)) return 0;
    uint64_t off_name = 0ULL;
#ifdef KHUSH_KBUILD
    off_name = (uint64_t)offsetof(struct filename, name);
#endif
    uint64_t kstr_u = 0ULL;
    if (khush_ro_call_cfk(g_ro.cfk, &kstr_u,
                          (const void *)(uintptr_t)(fname_ptr + off_name), sizeof(kstr_u)) != 0 ||
        !khush_is_valid_kptr(kstr_u))
        return 0;

    char kbuf[256];
    int klen = khush_read_kstr_nofault(g_ro.cfk, g_ro.page_size, kbuf, sizeof(kbuf),
                                       (const char *)(uintptr_t)kstr_u);
    if (klen <= 0) return 0;
    if (!vfs_match_dfd_path(uid, wflags, dfd, kbuf)) return 0;

    static const char enoent_path[5] = { '/', 0x01, '/', 0x02, '\0' };
    if (g_ro.ctk &&
        (klen >= 4 || (kstr_u > fname_ptr && kstr_u - fname_ptr < 128ULL)) &&
        khush_ro_call_ctk(g_ro.ctk, (void *)(uintptr_t)kstr_u,
                          enoent_path, sizeof(enoent_path)) == 0) {
        return 1;
    }
    return 2;
}

static int flookup_pre(struct khush_kprobe *kp, struct khush_pt_regs *regs)
{
    (void)kp;
    if (__builtin_expect(!khush_gate_open(KHUSH_GATE_VFS_PATH), 1)) return 0;
    uint32_t uid = cur_uid();
    if (__builtin_expect(!khush_fast_watch_possible(uid), 1)) return 0;
    uint32_t wflags = khush_get_watch_flags(uid);
    if ((wflags & KHUSH_FLAG_VFS_STAT) == 0U) return 0;
    (void)vfs_poison_kfilename(uid, wflags, (int)(long)regs->regs[0], regs->regs[1]);
    return 0;
}

static int vfs_path_ino_pre(struct khush_kprobe *kp, struct khush_pt_regs *regs)
{
    (void)kp;
    if (__builtin_expect(!khush_gate_open(KHUSH_GATE_VFS_PATH | KHUSH_GATE_VFS_INO), 1)) return 0;
    uint32_t uid = cur_uid();
    if (__builtin_expect(!khush_fast_watch_possible(uid), 1)) return 0;
    uint32_t wflags = khush_get_watch_flags(uid);
    if ((wflags & KHUSH_FLAG_VFS_STAT) == 0U) return 0;
    if (khush_rt_path_match(uid, wflags, regs->regs[0], &g_calib, g_ro.cfk, g_fn_d_path))
        return kprobe_skip(regs, -ENOENT_VAL);
    return 0;
}

static int filp_open_entry(struct khush_kretprobe_instance *ri, struct khush_pt_regs *regs)
{
    if (__builtin_expect(!khush_gate_open(KHUSH_GATE_VFS_PATH | KHUSH_GATE_VFS_INO), 1)) return 1;
    uint32_t uid = cur_uid();
    if (__builtin_expect(!khush_fast_watch_possible(uid), 1)) return 1;
    uint32_t wflags = khush_get_watch_flags(uid);
    if ((wflags & KHUSH_FLAG_VFS_STAT) == 0U) return 1;

    uint8_t pre_hide = 0;
    if (khush_gate_open(KHUSH_GATE_VFS_PATH)) {
        int pr = vfs_poison_kfilename(uid, wflags, (int)(long)regs->regs[0], regs->regs[1]);
        if (pr == 1) return 1; /* poisoned in place; path_openat will return -ENOENT */
        if (pr == 2) pre_hide = 1;
    }

    struct filp_open_ctx c;
    c.uid      = uid;
    c.wflags   = wflags;
    c.pre_hide = pre_hide;
    khush_memcpy(ri->data, &c, sizeof(c));
    return 0;
}

static int filp_open_ret(struct khush_kretprobe_instance *ri, struct khush_pt_regs *regs)
{
    struct filp_open_ctx c;
    khush_memcpy(&c, ri->data, sizeof(c));
    uint64_t fptr = regs->regs[0];
    if (c.pre_hide) {
        if (khush_is_valid_kptr(fptr) && g_fn_fput)
            khush_rt_call_fput(g_fn_fput, (void *)(uintptr_t)fptr);
        regs->regs[0] = (uint64_t)(long)(-ENOENT_VAL);
        return 0;
    }
    if (!khush_is_valid_kptr(fptr) || !g_calib.ready || !g_fn_fput) return 0;
    uint64_t paddr = fptr + (uint64_t)g_calib.off_file_path;
    if (khush_rt_path_match(c.uid, c.wflags, paddr, &g_calib, g_ro.cfk, g_fn_d_path)) {
        khush_rt_call_fput(g_fn_fput, (void *)(uintptr_t)fptr);
        regs->regs[0] = (uint64_t)(long)(-ENOENT_VAL);
    }
    return 0;
}

static int getdents_entry(struct khush_kretprobe_instance *ri, struct khush_pt_regs *regs)
{
    if (__builtin_expect(!khush_gate_open(KHUSH_GATE_VFS_DENTS), 1)) return 1;
    uint32_t uid = cur_uid();
    if (__builtin_expect(!khush_fast_watch_possible(uid), 1)) return 1;
    uint64_t self_key = 0ULL;
    uint32_t wflags = khush_get_watch_info(uid, &self_key);
    if ((wflags & KHUSH_FLAG_VFS_DENTS) == 0U) return 1;
    const struct khush_pt_regs *uregs = syscall_arg_regs(regs);
    if (!uregs || !uregs->regs[1]) return 1;

    struct getdents_ctx c;
    c.ubuf     = uregs->regs[1];
    c.self_key = self_key;
    c.fd       = (uint32_t)uregs->regs[0];
    c.uid      = uid;
    c.wflags   = wflags;
    khush_memcpy(ri->data, &c, sizeof(c));
    return 0;
}

static __attribute__((__noinline__)) void
getdents_filter_ret(const struct getdents_ctx *c, struct khush_pt_regs *regs, long nread)
{
    if (!g_calib.ready || !g_fn_fget || !g_fn_fput || !g_fn_d_path || !g_ro.cfk) return;
    void *f = khush_rt_call_fget(g_fn_fget, c->fd);
    if (!f) return;

    uint64_t fptr = (uint64_t)(uintptr_t)f;
    uint64_t paddr = fptr + (uint64_t)g_calib.off_file_path;
    uint64_t pair[2];
    char dbuf[256];
    char *dir = NULL;
    uint32_t dir_dev = 0;

    if (khush_ro_call_cfk(g_ro.cfk, pair, (const void *)(uintptr_t)paddr, sizeof(pair)) == 0 &&
        khush_is_valid_kptr(pair[0]) && khush_is_valid_kptr(pair[1])) {
        char *r = khush_rt_call_d_path(g_fn_d_path, (const void *)(uintptr_t)paddr,
                                       dbuf, (int)sizeof(dbuf));
        if (r && !khush_is_err_ptr(r) && r >= dbuf && r < dbuf + sizeof(dbuf)) {
            dir = r;
            (void)khush_read_file_dev(&g_calib, g_ro.cfk, fptr, &dir_dev);
        }
    }
    khush_rt_call_fput(g_fn_fput, f);

    if (!dir) return;
    size_t new_len = (size_t)nread;
    if (khush_filter_dirents_user(c->uid, c->wflags, c->self_key, dir, dir_dev,
                                  (void *)(uintptr_t)c->ubuf, (size_t)nread, &new_len)) {
        regs->regs[0] = (uint64_t)new_len;
    }
}

static int getdents_ret(struct khush_kretprobe_instance *ri, struct khush_pt_regs *regs)
{
    long nread = (long)regs->regs[0];
    if (nread <= 0) return 0;
    struct getdents_ctx c;
    khush_memcpy(&c, ri->data, sizeof(c));
    getdents_filter_ret(&c, regs, nread);
    return 0;
}

static int prio_pre(struct khush_kprobe *kp, struct khush_pt_regs *regs)
{
    (void)kp;
    if (__builtin_expect(!khush_gate_open(KHUSH_GATE_VFS_PRIO), 1)) return 0;
    const struct khush_pt_regs *uregs = syscall_arg_regs(regs);
    if (!uregs) return 0;
    if (khush_should_hide_prio(cur_uid(), (int)(long)uregs->regs[0],
                               (int)(long)uregs->regs[1], KHUSH_PRIO_USER))
        return kprobe_skip(regs, -ESRCH_VAL);
    return 0;
}

static int ioprio_pre(struct khush_kprobe *kp, struct khush_pt_regs *regs)
{
    (void)kp;
    if (__builtin_expect(!khush_gate_open(KHUSH_GATE_VFS_PRIO), 1)) return 0;
    const struct khush_pt_regs *uregs = syscall_arg_regs(regs);
    if (!uregs) return 0;
    if (khush_should_hide_prio(cur_uid(), (int)(long)uregs->regs[0],
                               (int)(long)uregs->regs[1], KHUSH_IOPRIO_WHO_USER))
        return kprobe_skip(regs, -ESRCH_VAL);
    return 0;
}

static int writev_pre(struct khush_kprobe *kp, struct khush_pt_regs *regs)
{
    (void)kp;
    if (__builtin_expect(!khush_gate_open(KHUSH_GATE_VFS_LOGV) || g_khush.log_suppress_total <= 0, 1))
        return 0;
    const struct khush_pt_regs *uregs = syscall_arg_regs(regs);
    if (!uregs) return 0;
    int is_compat = g_syscall_wrapper && ((uregs->pstate & 0x10ULL) != 0ULL);
    long fake_ret = 0;
    if (khush_should_suppress_writev_ex(cur_uid(), (const void *)uregs->regs[1],
                                        (int)(long)uregs->regs[2], is_compat, &fake_ret))
        return kprobe_skip(regs, fake_ret);
    return 0;
}

#ifndef KHUSH_KBUILD
static __attribute__((__noinline__)) long run_calib_task(const char *argstr)
{
    if (!g_ro.cfk || !g_fn_gettid) return -1;
    uint64_t tid_u = 0, egid_u = 0, fsuid_u = 0, fsgid_u = 0;
    const char *p = argstr;
    if (!(p = khush_parse_u64_ws(p, &tid_u))) return -1;
    if (!(p = khush_parse_u64_ws(p, &egid_u))) return -1;
    if (!(p = khush_parse_u64_ws(p, &fsuid_u))) return -1;
    if (!(p = khush_parse_u64_ws(p, &fsgid_u))) return -1;
    if (egid_u < 10000ULL || fsuid_u < 10000ULL || fsgid_u < 10000ULL) return -1;
    uint32_t ktid = (uint32_t)g_fn_gettid(NULL);
    if (ktid == 0U || ktid != (uint32_t)tid_u) return -1;

    uint64_t task = read_sp_el0();
    if (!khush_is_valid_kptr(task)) return -1;

    int found_pid = -1, found_cred = -1, found_uid_off = -1;
    uint8_t tbuf[256];
    for (int base = 0x100; base < 0x1800; base += 240) {
        if (khush_ro_call_cfk(g_ro.cfk, tbuf, (const void *)(uintptr_t)(task + (uint64_t)base), sizeof(tbuf)) != 0)
            break;
        if (found_pid < 0) {
            for (int o = 0; o + 8 <= (int)sizeof(tbuf); o += 4) {
                uint32_t v0 = 0, v1 = 0;
                khush_memcpy(&v0, tbuf + o, 4U);
                khush_memcpy(&v1, tbuf + o + 4, 4U);
                if (v0 == ktid && v1 == ktid) { found_pid = base + o; break; }
            }
        }
        if (found_cred < 0) {
            for (int o = 0; o + 16 <= (int)sizeof(tbuf); o += 8) {
                uint64_t p0 = 0, p1 = 0;
                khush_memcpy(&p0, tbuf + o, 8U);
                khush_memcpy(&p1, tbuf + o + 8, 8U);
                if (p0 != p1 || !khush_is_valid_kptr(p0)) continue;
                uint8_t cbuf[64];
                if (khush_ro_call_cfk(g_ro.cfk, cbuf, (const void *)(uintptr_t)p0, sizeof(cbuf)) != 0)
                    continue;
                for (int co = 0; co + 32 <= (int)sizeof(cbuf); co += 4) {
                    uint32_t w[8];
                    khush_memcpy(w, cbuf + co, sizeof(w));
                    if (w[0] == 0U && w[1] == 0U && w[2] == 0U &&
                        w[4] == 0U && w[5] == (uint32_t)egid_u &&
                        w[6] == (uint32_t)fsuid_u && w[7] == (uint32_t)fsgid_u) {
                        found_cred = base + o + 8;
                        found_uid_off = co;
                        break;
                    }
                }
                if (found_cred >= 0) break;
            }
        }
        if (found_pid >= 0 && found_cred >= 0) break;
    }

    if (found_pid < 0 || found_cred < 0 || found_uid_off < 0) return -1;
    g_tcalib.off_task_pid  = found_pid;
    g_tcalib.off_task_cred = found_cred;
    g_tcalib.off_cred_uid  = found_uid_off;
    __atomic_store_n(&g_tcalib.ready, 1, __ATOMIC_RELEASE);
    g_khush.task_calib_ok = 1;
    return 0;
}
#endif

static long handle_ctl_cmd(const void *cmd_u, void *out_u, int out_len)
{
    char cmd[256];
    long n = read_ustr_cmd(cmd, sizeof(cmd), cmd_u);
    if (n <= 1) return -1;
    cmd[sizeof(cmd) - 1] = '\0';

    char reply[512];
    reply[0] = '\0';
    long rc;
    if (khush_memcmp(cmd, "calib2 ", 7) == 0) {
#ifdef KHUSH_KBUILD
        rc = 0;
        khush_memcpy(reply, "ok", 3);
#else
        rc = khush_run_calib2(cmd + 7, &g_calib, g_ro.cfk, g_fn_fget, g_fn_fput,
                              g_fn_d_path, g_kver.kver_68);
        khush_memcpy(reply, rc == 0 ? "ok" : "err: calib2", rc == 0 ? 3 : 12);
#endif
    } else if (khush_memcmp(cmd, "calib_task ", 11) == 0) {
#ifdef KHUSH_KBUILD
        g_khush.task_calib_ok = 1;
        rc = 0;
        khush_memcpy(reply, "ok", 3);
#else
        rc = run_calib_task(cmd + 11);
        khush_memcpy(reply, rc == 0 ? "ok" : "err: calib_task", rc == 0 ? 3 : 16);
#endif
    } else {
        rc = khush_ctl_exec(cmd, reply, sizeof(reply));
    }

    if (out_u && out_len > 1 && reply[0]) {
        size_t rlen = khush_strlen(reply);
        if (rlen >= (size_t)out_len) {
            rlen = (size_t)out_len - 1;
            reply[rlen] = '\0';
        }
        (void)khush_os_copy_to_user(out_u, reply, rlen + 1);
    }
    return rc;
}

static int reboot_ctl_pre(struct khush_kprobe *kp, struct khush_pt_regs *regs)
{
    (void)kp;
    const struct khush_pt_regs *uregs = syscall_arg_regs(regs);
    if (!uregs ||
        (uint32_t)uregs->regs[0] != KHUSH_CTL_MAGIC1 ||
        (uint32_t)uregs->regs[1] != KHUSH_CTL_MAGIC2)
        return 0;
    if (cur_uid() != 0U) return 0;

    struct khush_ctl_req req;
    if (!uregs->regs[3] ||
        khush_os_copy_from_user(&req, (const void *)uregs->regs[3], sizeof(req)) != 0)
        return kprobe_skip(regs, -1);

    long rc = handle_ctl_cmd((const void *)(uintptr_t)req.cmd_ptr,
                             (void *)(uintptr_t)req.out_ptr,
                             (int)req.out_len);
    return kprobe_skip(regs, rc);
}

static int prctl_pre(struct khush_kprobe *kp, struct khush_pt_regs *regs)
{
    (void)kp;
    const struct khush_pt_regs *uregs = syscall_arg_regs(regs);
    if (!uregs || (uint32_t)uregs->regs[0] != KHUSH_PRCTL_MAGIC) return 0;
    if (cur_uid() != 0U) return 0;
    long rc = handle_ctl_cmd((const void *)uregs->regs[1],
                             (void *)uregs->regs[2],
                             (int)(long)uregs->regs[3]);
    return kprobe_skip(regs, rc);
}

static struct khush_kretprobe g_btx_rp, g_bcopy_rp, g_bioctl_rp, g_rbioctl_rp;
static struct khush_kretprobe g_filp_open_rp, g_getdents_rp;
static struct khush_kprobe    g_flookup_kp, g_vfs_getattr_kp, g_vfs_getattr_nosec_kp;
static struct khush_kprobe    g_prio_kps[4], g_writev_kp, g_ctl_kp;
static int g_ctl_ok, g_bioctl_ok, g_rbioctl_ok;
static int g_flookup_ok, g_vfs_getattr_ok, g_vfs_getattr_nosec_ok, g_filp_open_ok, g_getdents_ok;

/* Check whether an arm64 function body directly branches (B/BL) to target. */
static int arm64_func_calls_target(uint64_t fn_addr, uint64_t target)
{
    if (!g_ro.cfk || !khush_is_valid_kptr(fn_addr) || !khush_is_valid_kptr(target))
        return 0;
    uint32_t insns[64];
    if (khush_ro_call_cfk(g_ro.cfk, insns, (const void *)(uintptr_t)fn_addr, sizeof(insns)) != 0)
        return 0;
    for (int i = 0; i < 64; i++) {
        uint32_t w = insns[i];
        if ((w & 0x7C000000U) == 0x14000000U) {
            int32_t imm26 = (int32_t)(w & 0x03FFFFFFU);
            if (imm26 & 0x02000000) imm26 |= (int32_t)0xFC000000U;
            uint64_t dest = (fn_addr + ((uint64_t)i << 2)) + (uint64_t)((int64_t)imm26 << 2);
            if (dest == target) return 1;
        }
        if (w == 0xD65F03C0U || (w & 0xFFFFFBFFU) == 0xD65F0BFFU)
            break;
    }
    return 0;
}

static int reg_kp(struct khush_kprobe *kp, const char *sym,
                  int (*pre)(struct khush_kprobe *, struct khush_pt_regs *), int start_disabled)
{
    khush_bzero(kp, sizeof(*kp));
    kp->symbol_name = sym;
    kp->pre_handler = pre;
#ifdef KHUSH_KBUILD
    if (start_disabled) kp->flags = KPROBE_FLAG_DISABLED;
#else
    (void)start_disabled;
#endif
    return register_kprobe(kp);
}

static int reg_rp(struct khush_kretprobe *rp, const char *sym,
                  int (*ent)(struct khush_kretprobe_instance *, struct khush_pt_regs *),
                  int (*ret)(struct khush_kretprobe_instance *, struct khush_pt_regs *),
                  size_t data_size, int start_disabled)
{
    khush_bzero(rp, sizeof(*rp));
    rp->kp.symbol_name = sym;
#ifdef KHUSH_KBUILD
    if (start_disabled) rp->kp.flags = KPROBE_FLAG_DISABLED;
#else
    (void)start_disabled;
#endif
    rp->entry_handler  = ent;
    rp->handler        = ret;
    rp->maxactive      = 256;
    rp->data_size      = data_size;
    return register_kretprobe(rp);
}

static int reg_rp_addr(struct khush_kretprobe *rp, void *addr,
                       int (*ent)(struct khush_kretprobe_instance *, struct khush_pt_regs *),
                       int (*ret)(struct khush_kretprobe_instance *, struct khush_pt_regs *),
                       size_t data_size, int start_disabled)
{
    khush_bzero(rp, sizeof(*rp));
#ifdef KHUSH_KBUILD
    rp->kp.addr = (kprobe_opcode_t *)addr;
    if (start_disabled) rp->kp.flags = KPROBE_FLAG_DISABLED;
#else
    rp->kp.addr = addr;
    (void)start_disabled;
#endif
    rp->entry_handler  = ent;
    rp->handler        = ret;
    rp->maxactive      = 256;
    rp->data_size      = data_size;
    return register_kretprobe(rp);
}

static uint64_t resolve_rust_binder_ioctl(khush_lookup_fn_t lookup, uint64_t c_bioctl)
{
    uint64_t addr = (uint64_t)khush_rt_call_lookup(lookup, "rust_binder_ioctl");
    if (khush_is_valid_kptr(addr) && addr != c_bioctl) return addr;

    uint64_t rfops = (uint64_t)khush_rt_call_lookup(lookup, "rust_binder_fops");
    if (!khush_is_valid_kptr(rfops) || !g_ro.cfk) return 0ULL;

#ifdef KHUSH_KBUILD
    uint64_t fn = 0ULL;
    if (khush_ro_call_cfk(g_ro.cfk, &fn,
                          (const void *)(uintptr_t)(rfops + offsetof(struct file_operations, unlocked_ioctl)),
                          sizeof(fn)) == 0 &&
        khush_is_valid_kptr(fn) && fn != c_bioctl) {
        return fn;
    }
    return 0ULL;
#else
    uint64_t cfops = (uint64_t)khush_rt_call_lookup(lookup, "binder_fops");
    if (!khush_is_valid_kptr(cfops) || !khush_is_valid_kptr(c_bioctl)) return 0ULL;
    uint64_t ptrs[32];
    if (khush_ro_call_cfk(g_ro.cfk, ptrs, (const void *)(uintptr_t)cfops, sizeof(ptrs)) != 0)
        return 0ULL;
    for (int i = 0; i < 32; i++) {
        if (ptrs[i] != c_bioctl) continue;
        uint64_t fn = 0ULL;
        if (khush_ro_call_cfk(g_ro.cfk, &fn,
                              (const void *)(uintptr_t)(rfops + (uint64_t)i * sizeof(uint64_t)),
                              sizeof(fn)) == 0 &&
            khush_is_valid_kptr(fn) && fn != c_bioctl) {
            return fn;
        }
        break;
    }
    return 0ULL;
#endif
}

static void lkm_unregister_all(void)
{
    if (g_ctl_ok) { unregister_kprobe(&g_ctl_kp); g_ctl_ok = 0; }
    khush_policy_set_enabled(0);
#ifdef KHUSH_KBUILD
    __atomic_store_n(&g_lkm_exiting, 1, __ATOMIC_RELEASE);
    cancel_work_sync(&g_probe_work);
    g_dyn_count = 0;
    g_dyn_enabled = 0;
#endif
    g_khush.probes_armed = 0U;

    if (g_khush.binder_active & (1 << 1)) {
        unregister_kretprobe(&g_btx_rp);
        unregister_kretprobe(&g_bcopy_rp);
    }
    if (g_bioctl_ok)  { unregister_kretprobe(&g_bioctl_rp);  g_bioctl_ok = 0; }
    if (g_rbioctl_ok) { unregister_kretprobe(&g_rbioctl_rp); g_rbioctl_ok = 0; }
    g_khush.binder_active = 0;

    if (g_getdents_ok) { unregister_kretprobe(&g_getdents_rp); g_getdents_ok = 0; }
    g_khush.dents_active = 0;

    if (g_flookup_ok)           { unregister_kprobe(&g_flookup_kp);           g_flookup_ok = 0; }
    if (g_vfs_getattr_nosec_ok) { unregister_kprobe(&g_vfs_getattr_nosec_kp); g_vfs_getattr_nosec_ok = 0; }
    if (g_vfs_getattr_ok)       { unregister_kprobe(&g_vfs_getattr_kp);       g_vfs_getattr_ok = 0; }
    if (g_filp_open_ok)         { unregister_kretprobe(&g_filp_open_rp);      g_filp_open_ok = 0; }
    g_khush.vfs_mode = 0;

    for (int i = 0; i < 4; i++) {
        if (g_khush.prio_mask & (1 << i)) unregister_kprobe(&g_prio_kps[i]);
    }
    g_khush.prio_mask = 0;

    if (g_khush.writev_active) { unregister_kprobe(&g_writev_kp); g_khush.writev_active = 0; }
}

#ifndef KHUSH_KBUILD
__attribute__((section(".text.__cfi_check"), used, aligned(4096)))
void __cfi_check(uint64_t id, void *ptr, void *diag)
{
    (void)id; (void)ptr; (void)diag;
}
#endif

#ifdef KHUSH_KBUILD
static int __init khush_lkm_init(void)
#else
int init_module(void)
#endif
{
    khush_policy_init();
    khush_binder_state_init();
    khush_bzero(&g_ro, sizeof(g_ro));
    khush_bzero(&g_calib, sizeof(g_calib));
    khush_bzero(&g_kver, sizeof(g_kver));
#ifdef KHUSH_KBUILD
    g_calib.off_file_path    = (int)offsetof(struct file, f_path);
    g_calib.off_file_inode   = (int)offsetof(struct file, f_inode);
    g_calib.off_dentry_inode = (int)offsetof(struct dentry, d_inode);
    g_calib.off_inode_ino    = (int)offsetof(struct inode, i_ino);
    g_calib.off_inode_gen    = (int)offsetof(struct inode, i_generation);
    g_calib.off_inode_sb     = (int)offsetof(struct inode, i_sb);
    g_calib.off_sb_dev       = (int)offsetof(struct super_block, s_dev);
    g_calib.ready            = 1;
    g_khush.ino_calib_ok     = 1;
    g_khush.task_calib_ok    = 1;
    g_kver.filldir_cont_ret  = (LINUX_VERSION_CODE >= KERNEL_VERSION(6, 1, 0)) ? 1ULL : 0ULL;
    g_kver.inode_perm_has_ns = (LINUX_VERSION_CODE >= KERNEL_VERSION(5, 12, 0)) ? 1 : 0;
    g_kver.kver_68           = (LINUX_VERSION_CODE >= KERNEL_VERSION(6, 8, 0)) ? 1 : 0;
    g_dyn_enabled = 0;
    g_dyn_count = 0;
    g_lkm_exiting = 0;
    g_probe_want_gen = 0;
    g_probe_done_gen = 0;
#else
    g_calib.off_dentry_inode = -1;
    g_calib.off_inode_gen    = -1;
    khush_bzero(&g_tcalib, sizeof(g_tcalib));
#endif
    g_ctl_ok = g_bioctl_ok = g_rbioctl_ok = 0;
    g_flookup_ok = g_vfs_getattr_ok = g_vfs_getattr_nosec_ok = g_filp_open_ok = g_getdents_ok = 0;

    struct khush_kprobe kp;
    khush_bzero(&kp, sizeof(kp));
    kp.symbol_name = "kallsyms_lookup_name";
    if (register_kprobe(&kp) != 0 || !kp.addr) return -1;
    khush_lookup_fn_t lookup = (khush_lookup_fn_t)kp.addr;
    unregister_kprobe(&kp);

    static const char *const cfu_syms[]  = { "copy_from_user_nofault", "probe_user_read" };
    static const char *const ctu_syms[]  = { "copy_to_user_nofault",   "probe_user_write" };
    static const char *const scfu_syms[] = { "strncpy_from_user_nofault", "strncpy_from_unsafe_user" };
    static const char *const fget_syms[] = { "fget_raw", "fget" };
    g_fn_cfu     = (copy_from_user_nofault_t)khush_lookup_first(lookup, cfu_syms, 2);
    g_fn_ctu     = (copy_to_user_nofault_t)khush_lookup_first(lookup, ctu_syms, 2);
    g_fn_cfu_std = (std_copy_from_user_t)khush_rt_call_lookup(lookup, "_copy_from_user");
    g_fn_ctu_std = (std_copy_to_user_t)khush_rt_call_lookup(lookup, "_copy_to_user");
#ifdef KHUSH_KBUILD
    g_fn_arch_cfu = (std_copy_from_user_t)khush_rt_call_lookup(lookup, "__arch_copy_from_user");
    g_fn_arch_ctu = (std_copy_to_user_t)khush_rt_call_lookup(lookup, "__arch_copy_to_user");
#endif
    g_fn_scfu    = (strncpy_from_user_nofault_t)khush_lookup_first(lookup, scfu_syms, 2);
    if ((!g_fn_cfu && !g_fn_cfu_std) || (!g_fn_ctu && !g_fn_ctu_std)) return -1;

    g_fn_fget = (khush_fget_fn_t)khush_lookup_first(lookup, fget_syms, 2);
    g_fn_fput = (khush_fput_fn_t)khush_rt_call_lookup(lookup, "fput");

#ifndef KHUSH_KBUILD
    static const char *const uid_syms[]  = { "__arm64_sys_getuid", "sys_getuid" };
    static const char *const tid_syms[]  = { "__arm64_sys_gettid", "__arm64_sys_getpid",
                                             "sys_gettid", "sys_getpid" };
    g_fn_getuid = (sys_getuid_t)khush_lookup_first(lookup, uid_syms, 2);
    g_fn_gettid = (sys_gettid_t)khush_lookup_first(lookup, tid_syms, 4);
    if (!g_fn_getuid || !g_fn_gettid) return -1;
#else
    g_fn_enable_kp  = (kprobe_ctrl_fn_t)khush_rt_call_lookup(lookup, "enable_kprobe");
    g_fn_disable_kp = (kprobe_ctrl_fn_t)khush_rt_call_lookup(lookup, "disable_kprobe");
    g_dyn_enabled   = (g_fn_enable_kp && g_fn_disable_kp) ? 1 : 0;
#endif

    g_fn_d_path         = (khush_d_path_fn_t)khush_rt_call_lookup(lookup, "d_path");
    g_fn_binder_copy_to = (binder_copy_to_t)khush_rt_call_lookup(lookup, "binder_alloc_copy_to_buffer");

    khush_ro_init_common(&g_ro, lookup);
    khush_detect_kver_common(&g_kver, &g_ro, lookup);

    g_syscall_wrapper = (khush_rt_call_lookup(lookup, "__arm64_sys_reboot") != 0UL ||
                         khush_rt_call_lookup(lookup, "__arm64_sys_prctl") != 0UL) ? 1 : 0;

#ifdef KHUSH_KBUILD
    int dis = g_dyn_enabled;
#else
    int dis = 0;
#endif
    uint32_t reg_gates = 0U;

    int bmask = 0;
    uint64_t c_bioctl = (uint64_t)khush_rt_call_lookup(lookup, "binder_ioctl");
    if (reg_rp(&g_bioctl_rp, "binder_ioctl", bioctl_entry, ioctl_ret,
               sizeof(struct khush_ioctl_ctx), dis) == 0) {
        g_bioctl_ok = 1;
        bmask |= (1 << 0);
#ifdef KHUSH_KBUILD
        dyn_track_probe(&g_bioctl_rp.kp, KHUSH_GATE_BINDER);
#endif
    }
    uint64_t rbio_addr = resolve_rust_binder_ioctl(lookup, c_bioctl);
    if (rbio_addr != 0ULL &&
        reg_rp_addr(&g_rbioctl_rp, (void *)(uintptr_t)rbio_addr, rbioctl_entry, ioctl_ret,
                    sizeof(struct khush_ioctl_ctx), dis) == 0) {
        g_rbioctl_ok = 1;
        bmask |= (1 << 0) | (1 << 2);
#ifdef KHUSH_KBUILD
        dyn_track_probe(&g_rbioctl_rp.kp, KHUSH_GATE_BINDER);
#endif
    }
    if (g_fn_binder_copy_to && g_ro.cfk) {
        if (reg_rp(&g_bcopy_rp, "binder_alloc_copy_user_to_buffer",
                   bcopy_entry, bcopy_ret, sizeof(struct copy_ctx), dis) == 0) {
            if (reg_rp(&g_btx_rp, "binder_transaction",
                       btx_entry, btx_ret, sizeof(uint32_t), dis) == 0) {
                bmask |= (1 << 1);
#ifdef KHUSH_KBUILD
                dyn_track_probe(&g_bcopy_rp.kp, KHUSH_GATE_BINDER);
                dyn_track_probe(&g_btx_rp.kp, KHUSH_GATE_BINDER);
#endif
            } else {
                unregister_kretprobe(&g_bcopy_rp);
            }
        }
    }
    g_khush.binder_active = bmask;
    if (bmask) reg_gates |= KHUSH_GATE_BINDER;

    int vmode = 0;
    if (g_ro.cfk) {
        if (g_ro.ctk && reg_kp(&g_flookup_kp, "filename_lookup", flookup_pre, dis) == 0) {
            g_flookup_ok = 1;
            vmode |= (1 << 0);
            reg_gates |= KHUSH_GATE_VFS_PATH;
#ifdef KHUSH_KBUILD
            dyn_track_probe(&g_flookup_kp, KHUSH_GATE_VFS_PATH);
#endif
        }
        uint64_t addr_vg  = (uint64_t)khush_rt_call_lookup(lookup, "vfs_getattr");
        uint64_t addr_vgn = (uint64_t)khush_rt_call_lookup(lookup, "vfs_getattr_nosec");
        int vg_calls_vgn  = arm64_func_calls_target(addr_vg, addr_vgn);
        if (addr_vgn && reg_kp(&g_vfs_getattr_nosec_kp, "vfs_getattr_nosec", vfs_path_ino_pre, dis) == 0) {
            g_vfs_getattr_nosec_ok = 1;
#ifdef KHUSH_KBUILD
            dyn_track_probe(&g_vfs_getattr_nosec_kp, KHUSH_GATE_VFS_PATH | KHUSH_GATE_VFS_INO);
#endif
        }
        if ((!g_vfs_getattr_nosec_ok || !vg_calls_vgn) &&
            reg_kp(&g_vfs_getattr_kp, "vfs_getattr", vfs_path_ino_pre, dis) == 0) {
            g_vfs_getattr_ok = 1;
#ifdef KHUSH_KBUILD
            dyn_track_probe(&g_vfs_getattr_kp, KHUSH_GATE_VFS_PATH | KHUSH_GATE_VFS_INO);
#endif
        }
        if (g_fn_fput &&
            reg_rp(&g_filp_open_rp, "do_filp_open", filp_open_entry, filp_open_ret,
                   sizeof(struct filp_open_ctx), dis) == 0) {
            g_filp_open_ok = 1;
#ifdef KHUSH_KBUILD
            dyn_track_probe(&g_filp_open_rp.kp, KHUSH_GATE_VFS_PATH | KHUSH_GATE_VFS_INO);
#endif
        }
        if (g_vfs_getattr_nosec_ok || g_vfs_getattr_ok || g_filp_open_ok) {
            vmode |= (1 << 1);
            reg_gates |= KHUSH_GATE_VFS_INO;
            if (!g_flookup_ok) {
                vmode |= (1 << 0);
                reg_gates |= KHUSH_GATE_VFS_PATH;
            }
        }
    }
    g_khush.vfs_mode = vmode;

    int dmode = 0;
    if (g_fn_fget && g_fn_fput && g_fn_d_path && g_ro.cfk &&
        reg_rp(&g_getdents_rp, g_syscall_wrapper ? "__arm64_sys_getdents64" : "sys_getdents64",
               getdents_entry, getdents_ret, sizeof(struct getdents_ctx), dis) == 0) {
        g_getdents_ok = 1;
        dmode |= (1 << 0);
        reg_gates |= KHUSH_GATE_VFS_DENTS;
#ifdef KHUSH_KBUILD
        dyn_track_probe(&g_getdents_rp.kp, KHUSH_GATE_VFS_DENTS);
#endif
    }
    g_khush.dents_active = dmode;

    static const struct {
        const char *wrap_sym;
        const char *raw_sym;
        int (*fn)(struct khush_kprobe *, struct khush_pt_regs *);
    } prio_defs[4] = {
        { "__arm64_sys_getpriority", "sys_getpriority", prio_pre   },
        { "__arm64_sys_ioprio_get",  "sys_ioprio_get",  ioprio_pre },
        { "__arm64_sys_setpriority", "sys_setpriority", prio_pre   },
        { "__arm64_sys_ioprio_set",  "sys_ioprio_set",  ioprio_pre },
    };
    int pmask = 0;
    for (int i = 0; i < 4; i++) {
        const char *sym = g_syscall_wrapper ? prio_defs[i].wrap_sym : prio_defs[i].raw_sym;
        if (reg_kp(&g_prio_kps[i], sym, prio_defs[i].fn, dis) == 0) {
            pmask |= (1 << i);
#ifdef KHUSH_KBUILD
            dyn_track_probe(&g_prio_kps[i], KHUSH_GATE_VFS_PRIO);
#endif
        }
    }
    g_khush.prio_mask = pmask;
    if (pmask) reg_gates |= KHUSH_GATE_VFS_PRIO;

    if (reg_kp(&g_writev_kp, g_syscall_wrapper ? "__arm64_sys_writev" : "sys_writev",
               writev_pre, dis) == 0) {
        g_khush.writev_active = 1;
        reg_gates |= KHUSH_GATE_VFS_LOGV;
#ifdef KHUSH_KBUILD
        dyn_track_probe(&g_writev_kp, KHUSH_GATE_VFS_LOGV);
#endif
    }

    if (!bmask && !vmode && !dmode) {
        lkm_unregister_all();
        return -1;
    }
    g_khush.probes_armed = dis ? 0U : reg_gates;

    if (reg_kp(&g_ctl_kp, g_syscall_wrapper ? "__arm64_sys_reboot" : "sys_reboot",
               reboot_ctl_pre, 0) != 0) {
        if (!g_syscall_wrapper || reg_kp(&g_ctl_kp, "sys_reboot", reboot_ctl_pre, 0) != 0) {
            if (reg_kp(&g_ctl_kp, g_syscall_wrapper ? "__arm64_sys_prctl" : "sys_prctl",
                       prctl_pre, 0) != 0) {
                lkm_unregister_all();
                return -1;
            }
        } else {
            g_syscall_wrapper = 0;
        }
    }
    g_ctl_ok = 1;
    KHUSH_TRACE(KHUSH_TEV_INIT, KHUSH_TACT_OK, 0U,
                ((uint32_t)bmask << 16) | ((uint32_t)vmode << 8) | (uint32_t)dmode,
                ((uint32_t)pmask << 8) | (uint32_t)g_khush.writev_active, "lkm", 3);
    return 0;
}

#ifdef KHUSH_KBUILD
static void __exit khush_lkm_exit(void)
#else
void cleanup_module(void)
#endif
{
    lkm_unregister_all();
}

#ifdef KHUSH_KBUILD
module_init(khush_lkm_init);
module_exit(khush_lkm_exit);
MODULE_LICENSE("GPL");
MODULE_AUTHOR("RabehX");
MODULE_VERSION(KHUSH_VERSION);
MODULE_DESCRIPTION("Kernel Binder IPC and VFS package filter");
#else
struct khush_linux_module {
    uint8_t pad0[0x18];
    char    name[56];
    uint8_t pad1[0x190 - 0x18 - 56];
    int   (*init)(void);
    uint8_t pad2[0x3c0 - 0x198];
    void  (*exit)(void);
    uint8_t pad3[0x400 - 0x3c8];
};
_Static_assert(sizeof(struct khush_linux_module) == 0x400, "module size");

__attribute__((section(".gnu.linkonce.this_module"), used, aligned(64)))
struct khush_linux_module __this_module = {
    .name = "khush",
    .init = init_module,
    .exit = cleanup_module,
};

__attribute__((section(".modinfo"), used, aligned(1)))
static const char modinfo_license[]  = "license=GPL";
__attribute__((section(".modinfo"), used, aligned(1)))
static const char modinfo_author[]   = "author=RabehX";
__attribute__((section(".modinfo"), used, aligned(1)))
static const char modinfo_version[]  = "version=" KHUSH_VERSION;
__attribute__((section(".modinfo"), used, aligned(1)))
static const char modinfo_name[]     = "name=khush";
__attribute__((section(".modinfo"), used, aligned(1)))
static const char modinfo_vermagic[] = "vermagic=" KHUSH_VERMAGIC;
__attribute__((section("__versions"), used, aligned(8)))
static const uint8_t modversions_empty[0];

__asm__(
    ".section .plt, \"ax\", @progbits\n"
    ".byte 0\n"
    ".section .init.plt, \"ax\", @progbits\n"
    ".byte 0\n"
    ".section .text.ftrace_trampoline, \"ax\", @progbits\n"
    ".byte 0\n"
    ".previous\n"
);
#endif
