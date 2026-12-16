#!/usr/bin/env bash
# SPDX-License-Identifier: GPL-3.0-or-later
# Usage:

set -euo pipefail

if [ "$#" -lt 2 ] || [ "$#" -gt 3 ]; then
    echo "usage: $0 <kernel-Image> <khush.ko> [log-file]" >&2
    exit 2
fi

SCRIPT_DIR="$(cd "$(dirname "$0")" && pwd)"
ROOT="$(cd "$SCRIPT_DIR/.." && pwd)"
KERNEL_IMAGE="$(realpath "$1")"
MODULE_KO="$(realpath "$2")"
LOG_FILE="${3:-}"
QEMU_BIN="${QEMU_BIN:-qemu-system-aarch64}"
QEMU_CPU="${QEMU_CPU:-max,pauth-impdef=on}"
QEMU_TIMEOUT="${QEMU_TIMEOUT:-180}"

[ -f "$KERNEL_IMAGE" ] || { echo "FAIL: kernel Image not found: $KERNEL_IMAGE" >&2; exit 2; }
[ -f "$MODULE_KO" ]    || { echo "FAIL: module .ko not found: $MODULE_KO" >&2; exit 2; }
command -v "$QEMU_BIN" >/dev/null 2>&1 || { echo "FAIL: $QEMU_BIN not found" >&2; exit 2; }
command -v cpio >/dev/null 2>&1 || { echo "FAIL: cpio not found" >&2; exit 2; }
command -v gzip >/dev/null 2>&1 || { echo "FAIL: gzip not found" >&2; exit 2; }

WORKDIR="$(mktemp -d "${TMPDIR:-/tmp}/khush-qemu-smoke.XXXXXX")"
trap 'rm -rf "$WORKDIR"' EXIT

if [ -z "$LOG_FILE" ]; then
    LOG_FILE="$WORKDIR/qemu.log"
else
    mkdir -p "$(dirname "$LOG_FILE")"
fi

if [ -z "${CROSS_CC:-}" ]; then
    if command -v aarch64-linux-gnu-gcc >/dev/null 2>&1; then
        CROSS_CC="aarch64-linux-gnu-gcc"
    else
        SDK_DIR="${ANDROID_HOME:-${ANDROID_SDK_ROOT:-$HOME/Android/Sdk}}"
        NDK_ROOT="${ANDROID_NDK_HOME:-${ANDROID_NDK_ROOT:-$(ls -d "$SDK_DIR"/ndk/* 2>/dev/null | sort -V | tail -n 1 || true)}}"
        if [ -n "$NDK_ROOT" ]; then
            CROSS_CC="$(ls "$NDK_ROOT"/toolchains/llvm/prebuilt/linux-x86_64/bin/aarch64-linux-android*-clang 2>/dev/null | sort -V | tail -n 1 || true)"
        fi
    fi
fi
[ -n "${CROSS_CC:-}" ] || { echo "FAIL: no aarch64 static compiler found (install gcc-aarch64-linux-gnu or set CROSS_CC)" >&2; exit 2; }

"$CROSS_CC" -O2 -static -Wall -Wextra -Werror -I"$ROOT/core" "$ROOT/cli/khush_ctl.c" -o "$WORKDIR/khush-ctl"

cat << 'EOF' > "$WORKDIR/smoke_init.c"
#define _GNU_SOURCE
#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <signal.h>
#include <stdarg.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mount.h>
#include <sys/reboot.h>
#include <sys/resource.h>
#include <sys/stat.h>
#include <sys/syscall.h>
#include <sys/sysmacros.h>
#include <sys/utsname.h>
#include <sys/wait.h>
#include <unistd.h>

#ifndef SYS_ioprio_get
#define SYS_ioprio_get 31
#endif
#ifndef SYS_delete_module
#define SYS_delete_module 106
#endif

static void poweroff_now(int code)
{
    fflush(NULL);
    sync();
    int fd = open("/proc/sysrq-trigger", O_WRONLY);
    (void)reboot(RB_POWER_OFF);
    if (fd >= 0) {
        if (write(fd, "o", 1) < 0) {}
        close(fd);
    }
    sleep(3);
    _exit(code);
}

static void fail_msg(const char *fmt, ...)
{
    va_list ap;
    fprintf(stderr, "KHUSH_QEMU_SMOKE_FAIL: ");
    va_start(ap, fmt);
    vfprintf(stderr, fmt, ap);
    va_end(ap);
    fputc('\n', stderr);
    poweroff_now(1);
}

static int run_ctl(char *out, size_t cap, const char *a1, const char *a2)
{
    if (out && cap > 0) out[0] = '\0';
    int pfd[2];
    if (pipe(pfd) != 0) return -1;

    pid_t pid = fork();
    if (pid < 0) {
        close(pfd[0]);
        close(pfd[1]);
        return -1;
    }
    if (pid == 0) {
        close(pfd[0]);
        (void)dup2(pfd[1], STDOUT_FILENO);
        (void)dup2(pfd[1], STDERR_FILENO);
        close(pfd[1]);
        char *argv[4] = { "/bin/khush-ctl", (char *)a1, (char *)a2, NULL };
        char *envp[2] = { "PATH=/bin", NULL };
        execve("/bin/khush-ctl", argv, envp);
        _exit(127);
    }
    close(pfd[1]);
    size_t used = 0;
    while (out && used + 1 < cap) {
        ssize_t n = read(pfd[0], out + used, cap - 1 - used);
        if (n <= 0) break;
        used += (size_t)n;
    }
    if (out && cap > 0) out[used] = '\0';
    char drain[256];
    while (read(pfd[0], drain, sizeof(drain)) > 0) {}
    close(pfd[0]);

    int st = 0;
    if (waitpid(pid, &st, 0) < 0) return -1;
    return (WIFEXITED(st) && WEXITSTATUS(st) == 0) ? 0 : -1;
}

static void must_raw(const char *cmd)
{
    char out[256];
    if (run_ctl(out, sizeof(out), "raw", cmd) != 0)
        fail_msg("raw '%s' failed: %s", cmd, out);
}

static void wait_probe_sync_guest(void)
{
    char out[128];
    for (int i = 0; i < 60; i++) {
        if (run_ctl(out, sizeof(out), "raw", "probe_sync") == 0) return;
        usleep(2000);
    }
    fail_msg("probe_sync timed out");
}

static int has_nonzero_counter(const char *status, const char *key)
{
    const char *p = strstr(status, key);
    if (!p) return 0;
    p += strlen(key);
    return (*p >= '1' && *p <= '9');
}

static pid_t spawn_uid_helper(uid_t uid)
{
    int pfd[2];
    if (pipe(pfd) != 0) return -1;
    pid_t pid = fork();
    if (pid < 0) {
        close(pfd[0]);
        close(pfd[1]);
        return -1;
    }
    if (pid == 0) {
        close(pfd[0]);
        if (setgid(uid) != 0 || setuid(uid) != 0) _exit(120);
        char b = 'R';
        if (write(pfd[1], &b, 1) != 1) _exit(121);
        close(pfd[1]);
        for (;;) pause();
    }
    close(pfd[1]);
    char ready = 0;
    ssize_t n = read(pfd[0], &ready, 1);
    close(pfd[0]);
    if (n != 1 || ready != 'R') {
        kill(pid, SIGKILL);
        waitpid(pid, NULL, 0);
        return -1;
    }
    return pid;
}

static void kill_helper(pid_t pid)
{
    if (pid > 0) {
        kill(pid, SIGKILL);
        waitpid(pid, NULL, 0);
    }
}

static int run_as_uid(uid_t uid, int (*fn)(void))
{
    pid_t pid = fork();
    if (pid < 0) return 1;
    if (pid == 0) {
        if (setgid(uid) != 0 || setuid(uid) != 0) _exit(1);
        _exit(fn() == 0 ? 0 : 1);
    }
    int st = 0;
    waitpid(pid, &st, 0);
    return (!WIFEXITED(st) || WEXITSTATUS(st) != 0) ? 1 : 0;
}

static int check_dir_visibility(const char *dir, const char *hidden_name, const char *visible_name)
{
    DIR *d = opendir(dir);
    if (!d) return 1;
    int saw_hidden = 0, saw_visible = 0;
    struct dirent *de;
    while ((de = readdir(d)) != NULL) {
        if (hidden_name && strcmp(de->d_name, hidden_name) == 0) saw_hidden = 1;
        if (visible_name && strcmp(de->d_name, visible_name) == 0) saw_visible = 1;
    }
    closedir(d);
    if (hidden_name && saw_hidden) return 1;
    if (visible_name && !saw_visible) return 1;
    return 0;
}

static int expect_stat_enoent(const char *path)
{
    struct stat st;
    errno = 0;
    return (stat(path, &st) == -1 && errno == ENOENT) ? 0 : 1;
}

static int expect_stat_ok(const char *path)
{
    struct stat st;
    return stat(path, &st) == 0 ? 0 : 1;
}

static int expect_open_enoent(const char *path)
{
    errno = 0;
    int fd = open(path, O_RDONLY);
    if (fd >= 0) { close(fd); return 1; }
    return errno == ENOENT ? 0 : 1;
}

static int expect_open_ok(const char *path)
{
    int fd = open(path, O_RDONLY);
    if (fd < 0) return 1;
    close(fd);
    return 0;
}

static int probe_ipc_only_child(void)
{
    int errs = 0;
    errs += expect_stat_ok("/data/data/com.khush.hidden");
    errs += expect_open_ok("/tmp/khush_ino_target");
    errno = 0;
    if (getpriority(PRIO_USER, 10300) == -1 && errno != 0) errs++;
    return errs;
}

static int probe_standard_child(void)
{
    int errs = 0;
    errs += expect_stat_enoent("/data/data/com.khush.hidden");
    errs += expect_stat_enoent("/sdcard/KhushSecret");
    errs += expect_stat_ok("/data/data/com.khush.visible");
    errs += expect_stat_ok("/sdcard/KhushNormal");
    errs += expect_stat_ok("/data/data/com.khush.watcher/cache/com.khush.hidden");
    errs += expect_open_enoent("/tmp/khush_ino_target");
    errs += check_dir_visibility("/data/data", "com.khush.hidden", "com.khush.visible");
    errs += check_dir_visibility("/sdcard", "KhushSecret", "KhushNormal");
    errno = 0;
    if (getpriority(PRIO_USER, 10300) == -1 && errno != 0) errs++;
    return errs;
}

static int probe_strict_child(void)
{
    int errs = 0;
    errs += expect_stat_enoent("/data/data/com.khush.hidden");
    errs += expect_open_enoent("/tmp/khush_ino_target");
    errs += check_dir_visibility("/data/data", "com.khush.hidden", "com.khush.visible");
    errno = 0;
    if (getpriority(PRIO_USER, 10300) != -1 || errno != ESRCH) errs++;
    errno = 0;
    if (syscall(SYS_ioprio_get, 3, 10300) != -1 || errno != ESRCH) errs++;
    return errs;
}

static int probe_allowlist_watcher_child(void)
{
    int errs = 0;
    errs += expect_stat_ok("/data/data/com.khush.watcher");
    errs += expect_stat_ok("/data/data/com.khush.system");
    errs += expect_stat_enoent("/data/data/com.khush.other");
    errs += expect_stat_enoent("/data/data/com.khush.hidden");
    errs += expect_open_enoent("/tmp/khush_iso_ino");
    errs += check_dir_visibility("/data/data", "com.khush.other", "com.khush.system");
    errs += check_dir_visibility("/data/data", "com.khush.hidden", "com.khush.watcher");
    errno = 0;
    if (getpriority(PRIO_USER, 10400) == -1 && errno != 0) errs++;
    errno = 0;
    if (getpriority(PRIO_USER, 10500) != -1 || errno != ESRCH) errs++;
    return errs;
}

static int probe_allowlist_denylist_peer_child(void)
{
    int errs = 0;
    errs += expect_stat_ok("/data/data/com.khush.other");
    errs += expect_open_ok("/tmp/khush_iso_ino");
    errs += expect_stat_enoent("/data/data/com.khush.hidden");
    return errs;
}

static int probe_post_unload_child(void)
{
    return expect_stat_ok("/data/data/com.khush.hidden");
}

static void fmt_ino_cmd(char *dst, size_t cap, const char *path, const char *suffix)
{
    struct stat st;
    if (lstat(path, &st) != 0) fail_msg("lstat(%s): %s", path, strerror(errno));
    uint32_t kdev = (((uint32_t)major(st.st_dev)) << 20) | ((uint32_t)minor(st.st_dev) & 0xFFFFFU);
    if (suffix && suffix[0])
        snprintf(dst, cap, "ino %u %llu %s", kdev, (unsigned long long)st.st_ino, suffix);
    else
        snprintf(dst, cap, "ino %u %llu", kdev, (unsigned long long)st.st_ino);
}

int main(void)
{
    (void)mount("proc", "/proc", "proc", 0, NULL);
    (void)mount("sysfs", "/sys", "sysfs", 0, NULL);
    if (mount("devtmpfs", "/dev", "devtmpfs", 0, NULL) != 0)
        (void)mount("tmpfs", "/dev", "tmpfs", 0, NULL);

    (void)mknod("/dev/console", S_IFCHR | 0600, makedev(5, 1));
    (void)mknod("/dev/null",    S_IFCHR | 0666, makedev(1, 3));
    (void)mknod("/dev/zero",    S_IFCHR | 0666, makedev(1, 5));
    (void)mknod("/dev/kmsg",    S_IFCHR | 0644, makedev(1, 11));

    int cfd = open("/dev/console", O_RDWR);
    if (cfd >= 0) {
        (void)dup2(cfd, STDIN_FILENO);
        (void)dup2(cfd, STDOUT_FILENO);
        (void)dup2(cfd, STDERR_FILENO);
        if (cfd > STDERR_FILENO) close(cfd);
    }

    static const char *const dirs_755[] = {
        "/", "/data", "/data/data", "/data/data/com.khush.hidden",
        "/data/data/com.khush.visible", "/data/data/com.khush.system",
        "/data/data/com.khush.other", "/data/data/com.khush.watcher",
        "/data/data/com.khush.watcher/cache", "/sdcard",
        "/sdcard/KhushSecret", "/sdcard/KhushNormal", "/tmp"
    };
    for (size_t i = 0; i < sizeof(dirs_755) / sizeof(dirs_755[0]); i++)
        (void)chmod(dirs_755[i], 0755);
    (void)chmod("/data/adb/khush", 0700);

    struct utsname uts;
    if (uname(&uts) == 0)
        printf("=== KHUSH SMOKE START ===\nkernel: %s %s\n", uts.sysname, uts.release);
    else
        printf("=== KHUSH SMOKE START ===\n");

    char out[512];
    printf("[1/8] Loading /khush.ko via khush-ctl insmod\n");
    if (run_ctl(out, sizeof(out), "insmod", "/khush.ko") != 0)
        fail_msg("insmod failed: %s", out);

    printf("[2/8] Verifying empty-boot status\n");
    if (run_ctl(out, sizeof(out), "status", NULL) != 0)
        fail_msg("status failed: %s", out);
    printf("status: %s", out);
    static const char *const req_boot[] = {
        "ver=0.1 backend=lkm enabled=1", "binder=3", "vfs=3",
        "dents=1", "prio=15", "calib=1 tcalib=1", "gate=0 armed=0"
    };
    for (size_t i = 0; i < sizeof(req_boot) / sizeof(req_boot[0]); i++) {
        if (!strstr(out, req_boot[i]))
            fail_msg("boot status missing '%s': %s", req_boot[i], out);
    }

    char ino_cmd[128], iso_ino_cmd[128];
    fmt_ino_cmd(ino_cmd, sizeof(ino_cmd), "/tmp/khush_ino_target", NULL);
    fmt_ino_cmd(iso_ino_cmd, sizeof(iso_ino_cmd), "/tmp/khush_iso_ino", "10500 1");

    pid_t h10300 = spawn_uid_helper(10300);
    if (h10300 < 0) fail_msg("spawn_uid_helper(10300) failed");

    printf("[3/8] Testing IPC_ONLY (gate=1 armed=1)\n");
    must_raw("tx_begin");
    must_raw("watch 10200 1");
    must_raw("hide 10300 com.khush.hidden");
    must_raw(ino_cmd);
    must_raw("tx_commit");
    wait_probe_sync_guest();
    if (run_ctl(out, sizeof(out), "status", NULL) != 0 || !strstr(out, "gate=1 armed=1"))
        fail_msg("IPC_ONLY gate mismatch: %s", out);
    if (run_as_uid(10200, probe_ipc_only_child) != 0)
        fail_msg("IPC_ONLY probe failed");

    printf("[4/8] Testing STANDARD (gate=15 armed=15)\n");
    must_raw("tx_begin");
    must_raw("watch 10200 11");
    must_raw("hide 10300 com.khush.hidden");
    must_raw("hidepath /sdcard/KhushSecret");
    must_raw(ino_cmd);
    must_raw("tx_commit");
    wait_probe_sync_guest();
    if (run_ctl(out, sizeof(out), "status", NULL) != 0 || !strstr(out, "gate=15 armed=15"))
        fail_msg("STANDARD gate mismatch: %s", out);
    if (run_as_uid(10200, probe_standard_child) != 0)
        fail_msg("STANDARD probe failed");

    printf("[5/8] Testing STRICT (gate=63 armed=63)\n");
    must_raw("tx_begin");
    must_raw("watch 10200 63");
    must_raw("hide 10300 com.khush.hidden");
    must_raw("hidepath /sdcard/KhushSecret");
    must_raw(ino_cmd);
    must_raw("tx_commit");
    wait_probe_sync_guest();
    if (run_ctl(out, sizeof(out), "status", NULL) != 0 || !strstr(out, "gate=63 armed=63"))
        fail_msg("STRICT gate mismatch: %s", out);
    if (run_as_uid(10200, probe_strict_child) != 0)
        fail_msg("STRICT probe failed");
    kill_helper(h10300);

    if (run_ctl(out, sizeof(out), "status", NULL) != 0 ||
        !has_nonzero_counter(out, "vfs_hushed=") ||
        !has_nonzero_counter(out, "ino_hushed=") ||
        !has_nonzero_counter(out, "dents_hushed=") ||
        !has_nonzero_counter(out, "prio_hushed="))
        fail_msg("STRICT counters did not increment: %s", out);

    printf("[6/8] Testing ALLOWLIST (Isolation) + mixed DENYLIST\n");
    pid_t h10400 = spawn_uid_helper(10400);
    pid_t h10500 = spawn_uid_helper(10500);
    if (h10400 < 0 || h10500 < 0) fail_msg("spawn_uid_helper(10400/10500) failed");
    must_raw("tx_begin");
    must_raw("watch 10200 319 com.khush.watcher");
    must_raw("watch 10201 63 com.khush.denier");
    must_raw("allow com.khush.system 10400");
    must_raw("iso_pkg com.khush.other");
    must_raw("hide 10300 com.khush.hidden");
    must_raw(iso_ino_cmd);
    must_raw("tx_commit");
    wait_probe_sync_guest();
    if (run_ctl(out, sizeof(out), "status", NULL) != 0 || !strstr(out, "allowed=1 iso=1"))
        fail_msg("ALLOWLIST status mismatch: %s", out);
    if (run_as_uid(10200, probe_allowlist_watcher_child) != 0)
        fail_msg("ALLOWLIST watcher probe failed");
    if (run_as_uid(10201, probe_allowlist_denylist_peer_child) != 0)
        fail_msg("ALLOWLIST denylist peer probe failed");
    kill_helper(h10400);
    kill_helper(h10500);

    printf("[7/8] Unloading khush via delete_module\n");
    if (syscall(SYS_delete_module, "khush", 0) != 0)
        fail_msg("delete_module(khush): %s", strerror(errno));

    printf("[8/8] Verifying teardown after unload\n");
    if (run_ctl(out, sizeof(out), "status", NULL) == 0)
        fail_msg("status still succeeded after unload");
    if (run_as_uid(10200, probe_post_unload_child) != 0)
        fail_msg("post-unload visibility check failed");

    printf("=== KHUSH SMOKE END ===\nKHUSH_QEMU_SMOKE_PASS\n");
    poweroff_now(0);
    return 0;
}
EOF
"$CROSS_CC" -O2 -static -Wall -Wextra -Werror "$WORKDIR/smoke_init.c" -o "$WORKDIR/init"

ROOTFS="$WORKDIR/rootfs"
mkdir -p "$ROOTFS/bin" "$ROOTFS/dev" "$ROOTFS/proc" "$ROOTFS/sys" "$ROOTFS/tmp" \
         "$ROOTFS/data/adb/khush" \
         "$ROOTFS/data/data/com.khush.hidden" \
         "$ROOTFS/data/data/com.khush.visible" \
         "$ROOTFS/data/data/com.khush.system" \
         "$ROOTFS/data/data/com.khush.other" \
         "$ROOTFS/data/data/com.khush.watcher/cache" \
         "$ROOTFS/sdcard/KhushSecret" \
         "$ROOTFS/sdcard/KhushNormal"

cp "$WORKDIR/init" "$ROOTFS/init"
cp "$WORKDIR/khush-ctl" "$ROOTFS/bin/khush-ctl"
cp "$MODULE_KO" "$ROOTFS/khush.ko"
chmod 0755 "$ROOTFS/init" "$ROOTFS/bin/khush-ctl"
chmod 0644 "$ROOTFS/khush.ko"

echo "hidden"   > "$ROOTFS/data/data/com.khush.hidden/probe.txt"
echo "visible"  > "$ROOTFS/data/data/com.khush.visible/probe.txt"
echo "system"   > "$ROOTFS/data/data/com.khush.system/probe.txt"
echo "other"    > "$ROOTFS/data/data/com.khush.other/probe.txt"
echo "honeypot" > "$ROOTFS/data/data/com.khush.watcher/cache/com.khush.hidden"
echo "ino_sec"  > "$ROOTFS/tmp/khush_ino_target"
echo "iso_sec"  > "$ROOTFS/tmp/khush_iso_ino"

INITRAMFS="$WORKDIR/initramfs.cpio.gz"
(cd "$ROOTFS" && find . -print0 | cpio --null -ov -R 0:0 --format=newc 2>/dev/null | gzip -1 > "$INITRAMFS")

echo "Booting QEMU aarch64 smoke test: image=$(basename "$KERNEL_IMAGE") module=$(basename "$MODULE_KO")"
set +e
timeout --foreground "$QEMU_TIMEOUT" "$QEMU_BIN" \
    -M virt \
    -cpu "$QEMU_CPU" \
    -smp 2 \
    -m 1024 \
    -nographic \
    -no-reboot \
    -nic none \
    -kernel "$KERNEL_IMAGE" \
    -initrd "$INITRAMFS" \
    -append "console=ttyAMA0 earlycon rdinit=/init panic=-1 oops=panic loglevel=7" \
    > "$LOG_FILE" 2>&1
QEMU_RC=$?
set -e

echo "--- QEMU serial log ($LOG_FILE, qemu rc=$QEMU_RC) ---"
cat "$LOG_FILE"
echo "--- End QEMU serial log ---"

if [ "$QEMU_RC" -eq 124 ]; then
    echo "FAIL: QEMU timed out after ${QEMU_TIMEOUT}s" >&2
    exit 1
fi
if ! grep -q "KHUSH_QEMU_SMOKE_PASS" "$LOG_FILE"; then
    echo "FAIL: KHUSH_QEMU_SMOKE_PASS sentinel missing" >&2
    exit 1
fi
if grep -q "KHUSH_QEMU_SMOKE_FAIL" "$LOG_FILE"; then
    echo "FAIL: guest reported KHUSH_QEMU_SMOKE_FAIL" >&2
    exit 1
fi
if grep -qE "Internal error:|Oops:|Kernel panic|kernel BUG at|CFI failure|Unable to handle kernel|Bad mode in " "$LOG_FILE"; then
    echo "FAIL: fatal kernel Oops/BUG/CFI/panic detected in QEMU log" >&2
    exit 1
fi
SMOKE_WINDOW="$(sed -n '/=== KHUSH SMOKE START ===/,/=== KHUSH SMOKE END ===/p' "$LOG_FILE")"
if grep -qE "BUG:|WARNING:|Call [Tt]race:|CFI failure|Oops" <<< "$SMOKE_WINDOW"; then
    echo "FAIL: kernel BUG/WARNING/Call trace detected during KHush load/test/unload window" >&2
    exit 1
fi

echo "PASS: QEMU aarch64 live boot smoke test passed for $(basename "$MODULE_KO")"
