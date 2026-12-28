/* SPDX-License-Identifier: GPL-3.0-or-later */
#include <compiler.h>
#include <kpmodule.h>
#include <hook.h>
#include <syscall.h>
#include <ksyms.h>
#include <kputils.h>
#include <kp_spinlock.h>
#include <linux/spinlock.h>
#include <uapi/asm-generic/errno.h>
#include <uapi/asm-generic/unistd.h>
#include "../core/core.h"
#include "../core/uapi.h"
#include "../core/arm64_ro_write.h"
#include "../core/kruntime.h"

KPM_NAME("khush");
KPM_VERSION(KHUSH_VERSION);
KPM_LICENSE("GPL-3.0-or-later");
KPM_AUTHOR("RabehX");
KPM_DESCRIPTION("Kernel Binder IPC and VFS package filter");

#ifndef __NR_ioprio_set
#define __NR_ioprio_set 30
#endif
#ifndef __NR_ioprio_get
#define __NR_ioprio_get 31
#endif
#ifndef __NR_writev
#define __NR_writev 66
#endif
#ifndef __NR_setpriority
#define __NR_setpriority 140
#endif
#ifndef __NR_getpriority
#define __NR_getpriority 141
#endif
#ifndef ENOENT
#define ENOENT 2
#endif
#ifndef ESRCH
#define ESRCH 3
#endif

_Static_assert(sizeof(spinlock_t) <= sizeof(khush_lock_t), "lock size");

typedef long (*copy_from_user_nofault_t)(void *dst, const void __user *src, size_t size);
typedef long (*copy_to_user_nofault_t)(void __user *dst, const void *src, size_t size);
typedef unsigned long (*std_copy_from_user_t)(void *to, const void __user *from, unsigned long n);
typedef unsigned long (*std_copy_to_user_t)(void *to, const void *from, unsigned long n);
typedef long (*sys_gettid_t)(const void *regs);
typedef int  (*binder_copy_to_t)(void *alloc, void *buffer, uint64_t off, void *src, size_t bytes);

static copy_from_user_nofault_t g_fn_cfu_nf;
static copy_to_user_nofault_t   g_fn_ctu_nf;
static std_copy_from_user_t     g_fn_cfu_std;
static std_copy_to_user_t       g_fn_ctu_std;
static std_copy_from_user_t     g_fn_arch_cfu;
static std_copy_to_user_t       g_fn_arch_ctu;
static sys_gettid_t             g_fn_gettid;
static khush_d_path_fn_t        g_fn_d_path;
static khush_fget_fn_t          g_fn_fget;
static khush_fput_fn_t          g_fn_fput;
static binder_copy_to_t         g_fn_binder_copy_to;
static struct khush_ro_writer   g_ro;
static struct khush_vfs_calib   g_calib;
static struct khush_kver_info   g_kver;

static void *g_fn_btx, *g_fn_bcopy, *g_fn_bioctl, *g_fn_rbioctl;
static void *g_fn_cwalk, *g_fn_vgetattr, *g_fn_vgetattr_ns, *g_fn_vopen, *g_fn_inoperm, *g_fn_iterdir, *g_fn_filldir;

static unsigned long kpm_lookup_cb(const char *name)
{
    return (unsigned long)kallsyms_lookup_name(name);
}

unsigned long khush_os_lock(khush_lock_t *l)
{
    return kp_private_spin_lock((spinlock_t *)l);
}

void khush_os_unlock(khush_lock_t *l, unsigned long flags)
{
    kp_private_spin_unlock((spinlock_t *)l, flags);
}

int khush_os_copy_from_user(void *dst, const void *uaddr, size_t n)
{
    if (!dst || !uaddr || n == 0) return -1;
    if (g_fn_cfu_nf) {
        if (g_fn_cfu_nf(dst, (const void __user *)uaddr, n) == 0) return 0;
        uint64_t raw = (uint64_t)(uintptr_t)uaddr;
        if ((raw >> 56) != 0ULL && khush_is_valid_uptr(uaddr, n)) {
            const void *untag = (const void *)(uintptr_t)(raw & 0x00FFFFFFFFFFFFFFULL);
            if (g_fn_cfu_nf(dst, (const void __user *)untag, n) == 0) return 0;
            if (g_fn_arch_cfu &&
                g_fn_arch_cfu(dst, (const void __user *)(uintptr_t)(raw & ~(1ULL << 55)),
                              (unsigned long)n) == 0UL)
                return 0;
        }
        return -1;
    }
    if (g_fn_cfu_std && khush_is_valid_uptr(uaddr, n))
        return g_fn_cfu_std(dst, (const void __user *)uaddr, (unsigned long)n) == 0UL ? 0 : -1;
    return -1;
}

int khush_os_copy_to_user(void *uaddr, const void *src, size_t n)
{
    if (!uaddr || !src || n == 0) return -1;
    if (g_fn_ctu_nf) {
        if (g_fn_ctu_nf((void __user *)uaddr, src, n) == 0) return 0;
        uint64_t raw = (uint64_t)(uintptr_t)uaddr;
        if ((raw >> 56) != 0ULL && khush_is_valid_uptr(uaddr, n)) {
            void *untag = (void *)(uintptr_t)(raw & 0x00FFFFFFFFFFFFFFULL);
            if (g_fn_ctu_nf((void __user *)untag, src, n) == 0) return 0;
            if (g_fn_arch_ctu &&
                g_fn_arch_ctu((void *)(uintptr_t)(raw & ~(1ULL << 55)),
                              src, (unsigned long)n) == 0UL)
                return 0;
        }
        return -1;
    }
    if (compat_copy_to_user((void __user *)uaddr, src, (int)n) == (int)n) return 0;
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
    return g_fn_binder_copy_to(alloc, buffer, off, (void *)src, n);
}

const char *khush_os_backend_name(void)
{
    return "kpm";
}

static inline uint32_t cur_tid(void)
{
    return g_fn_gettid ? (uint32_t)g_fn_gettid(NULL) : 0U;
}

static int resolve_uaccess(void)
{
    static const char *const cfu_syms[]  = { "copy_from_user_nofault", "probe_user_read" };
    static const char *const ctu_syms[]  = { "copy_to_user_nofault",   "probe_user_write" };
    static const char *const tid_syms[]  = { "__arm64_sys_gettid", "__arm64_sys_getpid",
                                             "sys_gettid", "sys_getpid" };
    static const char *const fget_syms[] = { "fget_raw", "fget" };

    g_fn_cfu_nf         = (copy_from_user_nofault_t)khush_lookup_first(kpm_lookup_cb, cfu_syms, 2);
    g_fn_ctu_nf         = (copy_to_user_nofault_t)khush_lookup_first(kpm_lookup_cb, ctu_syms, 2);
    g_fn_cfu_std        = (std_copy_from_user_t)kallsyms_lookup_name("_copy_from_user");
    g_fn_ctu_std        = (std_copy_to_user_t)kallsyms_lookup_name("_copy_to_user");
    g_fn_arch_cfu       = (std_copy_from_user_t)kallsyms_lookup_name("__arch_copy_from_user");
    g_fn_arch_ctu       = (std_copy_to_user_t)kallsyms_lookup_name("__arch_copy_to_user");
    g_fn_gettid         = (sys_gettid_t)khush_lookup_first(kpm_lookup_cb, tid_syms, 4);
    g_fn_d_path         = (khush_d_path_fn_t)kallsyms_lookup_name("d_path");
    g_fn_fget           = (khush_fget_fn_t)khush_lookup_first(kpm_lookup_cb, fget_syms, 2);
    g_fn_fput           = (khush_fput_fn_t)kallsyms_lookup_name("fput");
    g_fn_binder_copy_to = (binder_copy_to_t)kallsyms_lookup_name("binder_alloc_copy_to_buffer");

    khush_ro_init_common(&g_ro, kpm_lookup_cb);
    return ((g_fn_cfu_nf || g_fn_cfu_std) && g_fn_gettid) ? 0 : -1;
}

static void before_btx(hook_fargs5_t *a, void *u)
{
    (void)u;
    a->local.data0 = 0;
    if (__builtin_expect(!khush_gate_open(KHUSH_GATE_BINDER), 1)) return;
    if (__builtin_expect((int)(long)a->arg3 != 0, 0)) return;
    uint32_t uid = (uint32_t)current_uid();
    if (__builtin_expect(!khush_fast_watch_possible(uid), 1)) return;

    uint64_t tr_kptr = a->arg2;
    if (!khush_is_valid_kptr(tr_kptr) || !g_ro.cfk) return;

    struct khush_binder_tx_data tr;
    if (g_ro.cfk(&tr, (const void *)(uintptr_t)tr_kptr, sizeof(tr)) != 0) return;

    uint32_t tid = cur_tid();
    int dead_target = 0;
    if (!khush_binder_plan_tx(uid, tid, &tr, &dead_target)) return;

    if (dead_target && g_ro.ctk) {
        uint64_t dead = 0x7FFFFFFFULL;
        (void)g_ro.ctk((void *)(uintptr_t)tr_kptr, &dead, sizeof(dead));
        return;
    }

    if (khush_binder_tid_has_patches(tid)) a->local.data0 = (uint64_t)tid;
}

static void after_btx(hook_fargs5_t *a, void *u)
{
    (void)u;
    if (a->local.data0) khush_binder_clear_kbuf_patches((uint32_t)a->local.data0);
}

static void before_bcopy(hook_fargs5_t *a, void *u)
{
    (void)u;
    a->local.data0 = 0;
    if (__builtin_expect(!khush_has_armed_patches(), 1)) return;
    uint32_t tid = cur_tid();
    if (!khush_binder_tid_has_patches(tid)) return;
    a->local.data0 = 1;
    a->local.data1 = a->arg0;
    a->local.data2 = a->arg1;
    a->local.data3 = a->arg2;
    a->local.data4 = a->arg4;
}

static void after_bcopy(hook_fargs5_t *a, void *u)
{
    (void)u;
    if (!a->local.data0 || (long)a->ret != 0) return;
    khush_binder_apply_kbuf_patches(cur_tid(),
                                    (void *)(uintptr_t)a->local.data1,
                                    (void *)(uintptr_t)a->local.data2,
                                    a->local.data3, a->local.data4);
}

static void before_bioctl_common(hook_fargs3_t *a, int is_rust)
{
    a->local.data0 = 0;
    if (__builtin_expect(!khush_gate_open(KHUSH_GATE_BINDER), 1)) return;
    uint32_t cmd = (uint32_t)a->arg1;
    if (cmd != KHUSH_BINDER_WRITE_READ && cmd != KHUSH_BINDER_WRITE_READ32) return;
    uint32_t uid = (uint32_t)current_uid();
    if (__builtin_expect(!khush_fast_watch_possible(uid), 1)) return;

    struct khush_ioctl_ctx ctx;
    if (khush_binder_on_ioctl_enter_ex(uid, cur_tid(), (const void *)(uintptr_t)a->arg2,
                                       (cmd == KHUSH_BINDER_WRITE_READ32), is_rust, &ctx)) {
        a->local.data0 = 1ULL;
        a->local.data1 = (uint64_t)(uintptr_t)ctx.bwr_uaddr;
        a->local.data2 = ctx.orig_read_consumed;
        a->local.data3 = ((uint64_t)ctx.is_rust << 40) |
                         ((uint64_t)ctx.is_compat << 32) |
                         (uint64_t)ctx.tid;
    }
}

static void before_bioctl(hook_fargs3_t *a, void *u)
{
    (void)u;
    before_bioctl_common(a, 0);
}

static void before_rbioctl(hook_fargs3_t *a, void *u)
{
    (void)u;
    before_bioctl_common(a, 1);
}

static void after_bioctl(hook_fargs3_t *a, void *u)
{
    (void)u;
    if (!a->local.data0) return;
    struct khush_ioctl_ctx ctx;
    khush_bzero(&ctx, sizeof(ctx));
    ctx.bwr_uaddr = (const void *)(uintptr_t)a->local.data1;
    ctx.orig_read_consumed = a->local.data2;
    ctx.tid = (uint32_t)(a->local.data3 & 0xFFFFFFFFULL);
    ctx.is_compat = (uint16_t)((a->local.data3 >> 32) & 0xFFU);
    ctx.is_rust   = (uint16_t)((a->local.data3 >> 40) & 0xFFU);
    khush_binder_on_ioctl_exit((uint32_t)current_uid(), &ctx);
}

static void before_cwalk(hook_fargs1_t *a, void *u)
{
    (void)u;
    a->local.data0 = 0;
    if (__builtin_expect(!khush_gate_open(KHUSH_GATE_VFS_PATH), 1)) return;
    uint32_t uid = (uint32_t)current_uid();
    if (__builtin_expect(!khush_fast_watch_possible(uid), 1)) return;
    uint32_t wflags = khush_get_watch_flags(uid);
    if ((wflags & KHUSH_FLAG_VFS_STAT) == 0U) return;
    if (khush_is_valid_kptr(a->arg0)) {
        a->local.data0 = a->arg0;
        a->local.data1 = ((uint64_t)wflags << 32) | (uint64_t)uid;
    }
}

static void after_cwalk(hook_fargs1_t *a, void *u)
{
    (void)u;
    uint64_t nd_ptr = a->local.data0;
    if (!nd_ptr || (long)a->ret != 0) return;
    uint32_t uid = (uint32_t)(a->local.data1 & 0xFFFFFFFFULL);
    uint32_t wflags = (uint32_t)(a->local.data1 >> 32);
    if (khush_rt_cwalk_match(uid, wflags, nd_ptr, g_ro.cfk, g_fn_d_path))
        a->ret = (uint64_t)(long)(-ENOENT);
}

static void before_vfs_path_kpm(hook_fargs4_t *a, void *u)
{
    (void)u;
    if (__builtin_expect(!khush_gate_open(KHUSH_GATE_VFS_PATH | KHUSH_GATE_VFS_INO), 1)) return;
    uint32_t uid = (uint32_t)current_uid();
    if (__builtin_expect(!khush_fast_watch_possible(uid), 1)) return;
    uint32_t wflags = khush_get_watch_flags(uid);
    if ((wflags & KHUSH_FLAG_VFS_STAT) == 0U) return;
    if (khush_rt_path_match(uid, wflags, a->arg0, &g_calib, g_ro.cfk, g_fn_d_path)) {
        a->skip_origin = 1;
        a->ret = (uint64_t)(long)(-ENOENT);
    }
}

static void before_inoperm(hook_fargs3_t *a, void *u)
{
    (void)u;
    if (__builtin_expect(!khush_gate_open(KHUSH_GATE_VFS_INO), 1)) return;
    uint32_t uid = (uint32_t)current_uid();
    if (__builtin_expect(!khush_fast_watch_possible(uid), 1)) return;
    if (khush_rt_inoperm_match(uid, a->arg0, a->arg1, &g_calib, &g_kver, g_ro.cfk)) {
        a->skip_origin = 1;
        a->ret = (uint64_t)(long)(-ENOENT);
    }
}

static void before_iterdir(hook_fargs2_t *a, void *u)
{
    (void)u;
    a->local.data0 = 0;
    if (__builtin_expect(!khush_gate_open(KHUSH_GATE_VFS_DENTS), 1)) return;
    uint32_t uid = (uint32_t)current_uid();
    if (__builtin_expect(!khush_fast_watch_possible(uid), 1)) return;
    uint32_t tid = cur_tid();
    if (khush_rt_iterdir_enter(uid, tid, a->arg0, &g_calib, g_ro.cfk, g_fn_d_path))
        a->local.data0 = (uint64_t)tid;
}

static void after_iterdir(hook_fargs2_t *a, void *u)
{
    (void)u;
    if (a->local.data0) khush_tid_clear_dir_scope((uint32_t)a->local.data0);
}

static void before_filldir64(hook_fargs6_t *a, void *u)
{
    (void)u;
    if (__builtin_expect(!khush_gate_open(KHUSH_GATE_VFS_DENTS) || !khush_has_active_dir_scopes(), 1))
        return;
    uint32_t uid = (uint32_t)current_uid();
    if (__builtin_expect(!khush_fast_watch_possible(uid), 1)) return;
    if (khush_rt_filldir_match(uid, cur_tid(), a->arg1, (int)(long)a->arg2, a->arg4, g_ro.cfk)) {
        a->skip_origin = 1;
        a->ret = g_kver.filldir_cont_ret;
    }
}

static void before_prio_common(hook_fargs3_t *a, void *udata)
{
    if (__builtin_expect(!khush_gate_open(KHUSH_GATE_VFS_PRIO), 1)) return;
    int expect_which = (int)(uintptr_t)udata;
    if (khush_should_hide_prio((uint32_t)current_uid(),
                               (int)(long)syscall_argn(a, 0),
                               (int)(long)syscall_argn(a, 1), expect_which)) {
        a->skip_origin = 1;
        a->ret = (uint64_t)(long)(-ESRCH);
    }
}

static void before_writev(hook_fargs3_t *a, void *u)
{
    (void)u;
    if (__builtin_expect(!khush_gate_open(KHUSH_GATE_VFS_LOGV) ||
                         __atomic_load_n(&g_khush.log_suppress_total, __ATOMIC_RELAXED) <= 0, 1))
        return;
    int iovcnt = (int)(long)syscall_argn(a, 2);
    if (iovcnt < 3 || iovcnt > 8) return;
    uint32_t uid = (uint32_t)current_uid();
    if (__builtin_expect(!khush_fast_watch_possible(uid), 1)) return;
    if (!khush_rt_is_socket_fd((uint32_t)syscall_argn(a, 0), &g_calib, g_ro.cfk,
                               g_fn_fget, g_fn_fput, g_fn_d_path))
        return;
    long fake_ret = 0;
    if (khush_should_suppress_writev(uid,
                                     (const void *)syscall_argn(a, 1),
                                     iovcnt, &fake_ret)) {
        a->skip_origin = 1;
        a->ret = (uint64_t)fake_ret;
    }
}

static const struct { int nr; int narg; int expect; } g_prio_syscalls[4] = {
    { __NR_getpriority, 2, KHUSH_PRIO_USER },
    { __NR_ioprio_get,  2, KHUSH_IOPRIO_WHO_USER },
    { __NR_setpriority, 3, KHUSH_PRIO_USER },
    { __NR_ioprio_set,  3, KHUSH_IOPRIO_WHO_USER },
};

static long khush_control0(const char *ctl_args, char *__user out_msg, int outlen)
{
    char reply[512];
    reply[0] = '\0';
    long rc;
    if (ctl_args && khush_memcmp(ctl_args, "calib2 ", 7) == 0) {
        rc = khush_run_calib2(ctl_args + 7, &g_calib, g_ro.cfk, g_fn_fget, g_fn_fput,
                              g_fn_d_path, g_kver.kver_68);
        khush_memcpy(reply, rc == 0 ? "ok" : "err: calib2", rc == 0 ? 3 : 12);
    } else if (ctl_args && khush_memcmp(ctl_args, "calib_task ", 11) == 0) {
        g_khush.task_calib_ok = 1;
        rc = 0;
        khush_memcpy(reply, "ok", 3);
    } else {
        rc = khush_ctl_exec(ctl_args, reply, sizeof(reply));
    }
    if (out_msg && outlen > 1 && reply[0]) {
        size_t n = khush_strlen(reply);
        if (n >= (size_t)outlen) { n = (size_t)outlen - 1; reply[n] = '\0'; }
        (void)compat_copy_to_user(out_msg, reply, (int)(n + 1));
    }
    return rc;
}

static void kpm_unhook_all(void)
{
    khush_policy_set_enabled(0);
    g_khush.probes_armed = 0U;

    if ((g_khush.binder_active & (1 << 1)) && g_fn_btx)   hook_unwrap(g_fn_btx, before_btx, after_btx);
    if ((g_khush.binder_active & (1 << 1)) && g_fn_bcopy) hook_unwrap(g_fn_bcopy, before_bcopy, after_bcopy);
    if (g_fn_bioctl)  { hook_unwrap(g_fn_bioctl, before_bioctl, after_bioctl); g_fn_bioctl = NULL; }
    if (g_fn_rbioctl) { hook_unwrap(g_fn_rbioctl, before_rbioctl, after_bioctl); g_fn_rbioctl = NULL; }
    g_fn_btx = g_fn_bcopy = NULL;
    g_khush.binder_active = 0;

    if (g_fn_filldir) { hook_unwrap(g_fn_filldir, before_filldir64, NULL); g_fn_filldir = NULL; }
    if (g_fn_iterdir) { hook_unwrap(g_fn_iterdir, before_iterdir, after_iterdir); g_fn_iterdir = NULL; }
    g_khush.dents_active = 0;

    if (g_fn_cwalk)       { hook_unwrap(g_fn_cwalk, before_cwalk, after_cwalk); g_fn_cwalk = NULL; }
    if (g_fn_vgetattr_ns) { hook_unwrap(g_fn_vgetattr_ns, before_vfs_path_kpm, NULL); g_fn_vgetattr_ns = NULL; }
    if (g_fn_vgetattr)    { hook_unwrap(g_fn_vgetattr, before_vfs_path_kpm, NULL); g_fn_vgetattr = NULL; }
    if (g_fn_vopen)       { hook_unwrap(g_fn_vopen, before_vfs_path_kpm, NULL); g_fn_vopen = NULL; }
    if (g_fn_inoperm)  { hook_unwrap(g_fn_inoperm, before_inoperm, NULL); g_fn_inoperm = NULL; }
    g_khush.vfs_mode = 0;

    for (int i = 0; i < 4; i++) {
        if (g_khush.prio_mask & (1 << i))
            unhook_syscalln(g_prio_syscalls[i].nr, before_prio_common, NULL);
    }
    g_khush.prio_mask = 0;

    if (g_khush.writev_active) {
        unhook_syscalln(__NR_writev, before_writev, NULL);
        g_khush.writev_active = 0;
    }
}

static long khush_init(const char *args, const char *event, void *__user reserved)
{
    (void)args; (void)event; (void)reserved;
    khush_policy_init();
    khush_binder_state_init();
    khush_bzero(&g_calib, sizeof(g_calib));
    g_calib.off_dentry_inode = -1;
    g_calib.off_inode_gen    = -1;
    khush_bzero(&g_kver, sizeof(g_kver));
    g_khush.task_calib_ok = 1;
    g_fn_btx = g_fn_bcopy = g_fn_bioctl = g_fn_rbioctl = NULL;
    g_fn_cwalk = g_fn_vgetattr = g_fn_vgetattr_ns = g_fn_vopen = g_fn_inoperm = g_fn_iterdir = g_fn_filldir = NULL;

    if (resolve_uaccess() != 0) return -1;
    khush_detect_kver_common(&g_kver, &g_ro, kpm_lookup_cb);

    uint32_t armed = 0U;
    int bmask = 0;
    void *bio = (void *)kallsyms_lookup_name("binder_ioctl");
    if (bio && hook_wrap3(bio, before_bioctl, after_bioctl, NULL) == HOOK_NO_ERR) {
        g_fn_bioctl = bio;
        bmask |= (1 << 0);
    }
    uint64_t rbio_addr = khush_resolve_rust_binder_ioctl(kpm_lookup_cb, g_ro.cfk,
                                                         (uint64_t)(uintptr_t)bio, -1);
    void *rbio = (void *)(uintptr_t)rbio_addr;
    if (rbio && hook_wrap3(rbio, before_rbioctl, after_bioctl, NULL) == HOOK_NO_ERR) {
        g_fn_rbioctl = rbio;
        bmask |= (1 << 0) | (1 << 2);
    }
    if (g_fn_binder_copy_to && g_ro.cfk) {
        void *bc = (void *)kallsyms_lookup_name("binder_alloc_copy_user_to_buffer");
        void *bt = (void *)kallsyms_lookup_name("binder_transaction");
        if (bc && bt && hook_wrap5(bc, before_bcopy, after_bcopy, NULL) == HOOK_NO_ERR) {
            if (hook_wrap5(bt, before_btx, after_btx, NULL) == HOOK_NO_ERR) {
                g_fn_bcopy = bc;
                g_fn_btx = bt;
                bmask |= (1 << 1);
            } else {
                hook_unwrap(bc, before_bcopy, after_bcopy);
            }
        }
    }
    g_khush.binder_active = bmask;
    if (bmask) armed |= KHUSH_GATE_BINDER;

    int vmode = 0;
    if (g_fn_d_path && g_ro.cfk) {
        void *cw = (void *)kallsyms_lookup_name("complete_walk");
        if (cw && hook_wrap1(cw, before_cwalk, after_cwalk, NULL) == HOOK_NO_ERR) {
            g_fn_cwalk = cw;
            vmode |= (1 << 0);
            armed |= KHUSH_GATE_VFS_PATH;
        } else {
            void *vgn = (void *)kallsyms_lookup_name("vfs_getattr_nosec");
            void *vg  = (void *)kallsyms_lookup_name("vfs_getattr");
            void *vo  = (void *)kallsyms_lookup_name("vfs_open");
            int vg_calls_vgn = khush_arm64_func_calls_target(g_ro.cfk,
                                                             (uint64_t)(uintptr_t)vg,
                                                             (uint64_t)(uintptr_t)vgn);
            if (vgn && hook_wrap4(vgn, before_vfs_path_kpm, NULL, NULL) == HOOK_NO_ERR)
                g_fn_vgetattr_ns = vgn;
            if ((!g_fn_vgetattr_ns || !vg_calls_vgn) &&
                vg && hook_wrap4(vg, before_vfs_path_kpm, NULL, NULL) == HOOK_NO_ERR)
                g_fn_vgetattr = vg;
            if (vo && hook_wrap4(vo, before_vfs_path_kpm, NULL, NULL) == HOOK_NO_ERR)
                g_fn_vopen = vo;
            if (g_fn_vgetattr_ns || g_fn_vgetattr || g_fn_vopen) {
                vmode |= (1 << 0);
                armed |= KHUSH_GATE_VFS_PATH;
            }
        }
    }
    if (g_ro.cfk) {
        void *ip = (void *)kallsyms_lookup_name("inode_permission");
        if (ip && hook_wrap3(ip, before_inoperm, NULL, NULL) == HOOK_NO_ERR) {
            g_fn_inoperm = ip;
            vmode |= (1 << 1);
            armed |= KHUSH_GATE_VFS_INO;
        }
    }
    g_khush.vfs_mode = vmode;

    int dmode = 0;
    if (g_fn_d_path && g_ro.cfk) {
        void *id = (void *)kallsyms_lookup_name("iterate_dir");
        void *fd = (void *)kallsyms_lookup_name("filldir64");
        if (id && fd && hook_wrap2(id, before_iterdir, after_iterdir, NULL) == HOOK_NO_ERR) {
            if (hook_wrap6(fd, before_filldir64, NULL, NULL) == HOOK_NO_ERR) {
                g_fn_iterdir = id;
                g_fn_filldir = fd;
                dmode |= (1 << 0);
                armed |= KHUSH_GATE_VFS_DENTS;
            } else {
                hook_unwrap(id, before_iterdir, after_iterdir);
            }
        }
    }
    g_khush.dents_active = dmode;

    int pmask = 0;
    for (int i = 0; i < 4; i++) {
        if (hook_syscalln(g_prio_syscalls[i].nr, g_prio_syscalls[i].narg,
                          before_prio_common, NULL,
                          (void *)(uintptr_t)g_prio_syscalls[i].expect) == HOOK_NO_ERR)
            pmask |= (1 << i);
    }
    g_khush.prio_mask = pmask;
    if (pmask) armed |= KHUSH_GATE_VFS_PRIO;

    if (hook_syscalln(__NR_writev, 3, before_writev, NULL, NULL) == HOOK_NO_ERR) {
        g_khush.writev_active = 1;
        armed |= KHUSH_GATE_VFS_LOGV;
    }

    if (!bmask && !vmode && !dmode) {
        kpm_unhook_all();
        return -1;
    }
    g_khush.probes_armed = armed;
    KHUSH_TRACE(KHUSH_TEV_INIT, KHUSH_TACT_OK, 0U,
                ((uint32_t)bmask << 16) | ((uint32_t)vmode << 8) | (uint32_t)dmode,
                ((uint32_t)pmask << 8) | (uint32_t)g_khush.writev_active, "kpm", 3);
    return 0;
}

static long khush_exit(void *__user reserved)
{
    (void)reserved;
    kpm_unhook_all();
    return 0;
}

KPM_INIT(khush_init);
KPM_CTL0(khush_control0);
KPM_EXIT(khush_exit);
