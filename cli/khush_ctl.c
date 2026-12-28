/* SPDX-License-Identifier: GPL-3.0-or-later */
#define _GNU_SOURCE
#include <dirent.h>
#include <elf.h>
#include <errno.h>
#include <fcntl.h>
#include <poll.h>
#include <sched.h>
#include <signal.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/file.h>
#include <sys/inotify.h>
#include <sys/ioctl.h>
#include <sys/prctl.h>
#include <sys/stat.h>
#include <sys/syscall.h>
#include <sys/sysmacros.h>
#include <sys/utsname.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>

#include "../core/uapi.h"

#define KHUSH_MOD_NAME      "khush"
#define KHUSH_DATA_DIR      "/data/adb/khush"
#define KHUSH_POLICY_FILE   "/data/adb/khush/policy.conf"
#define KHUSH_POLICY_TMP    "/data/adb/khush/policy.conf.tmp"
#define KHUSH_LOCK_FILE     "/data/adb/khush/.lock"
#define KHUSH_STAMP_FILE    "/data/adb/khush/.reload_stamp"
#define KHUSH_SUPERKEY_FILE "/data/adb/khush/superkey"
#define KHUSH_PACKAGES_LIST "/data/system/packages.list"

#define KHUSH_PRCTL_MAGIC     0x4B485331
#ifndef KHUSH_FS_IOC_GETVERSION
#define KHUSH_FS_IOC_GETVERSION _IOR('v', 1, long)
#endif
#ifndef PR_GET_TAGGED_ADDR_CTRL
#define PR_GET_TAGGED_ADDR_CTRL 56
#endif
#ifndef CLONE_NEWNS
#define CLONE_NEWNS 0x00020000
#endif
#ifndef SYS_setns
#define SYS_setns 268
#endif
#define KHUSH_NR_SUPERCALL        45
#define SUPERCALL_KERNELPATCH_VER 0x1008
#define SUPERCALL_KPM_LOAD        0x1020
#define SUPERCALL_KPM_UNLOAD      0x1021
#define SUPERCALL_KPM_CONTROL     0x1022
#define KP_VER_CODE               0x000e00U

#define MAX_PKGS      4096
#define MAX_PKG_LEN   96
#define MAX_LINE      512
#define MAX_USER_IDS  16
#define MAX_REF_PKGS  256

#define PKG_F_HIDDEN     (1U << 0)
#define PKG_F_ALLOW      (1U << 1)
#define PKG_F_SYSTEM     (1U << 2)
#define PKG_F_USER       (1U << 3)
#define PKG_F_ISO        (1U << 4)
#define PKG_F_PUSHED     (1U << 5)
#define PKG_F_SEINFO_SYS (1U << 6)

struct pkg_uid {
    char     pkg[MAX_PKG_LEN];
    uint32_t uid;
    uint8_t  flags;
};

static struct pkg_uid *g_pkgs;
static int g_pkg_count;
static int g_pkg_cap;
static char g_user_ids[MAX_USER_IDS][16];
static int g_user_id_count;

static void getprop_val(const char *prop, char *out, size_t cap);

static void free_packages(void)
{
    free(g_pkgs);
    g_pkgs = NULL;
    g_pkg_count = 0;
    g_pkg_cap = 0;
}

static int acquire_policy_lock(void)
{
    (void)mkdir(KHUSH_DATA_DIR, 0700);
    int fd = open(KHUSH_LOCK_FILE, O_CREAT | O_RDWR | O_CLOEXEC, 0600);
    if (fd < 0) return -1;
    while (flock(fd, LOCK_EX) != 0) {
        if (errno != EINTR) {
            close(fd);
            return -1;
        }
    }
    return fd;
}

static void release_policy_lock(int fd)
{
    if (fd >= 0) {
        (void)flock(fd, LOCK_UN);
        close(fd);
    }
}

static uint32_t resolve_kp_ver(const char *key)
{
    static uint32_t cached_ver;
    if (cached_ver != 0U) return cached_ver;
    static const uint32_t probes[] = {
        KP_VER_CODE, 0x000d00U, 0x000c00U, 0x000b00U, 0x000a00U
    };
    for (size_t i = 0; i < sizeof(probes) / sizeof(probes[0]); i++) {
        long sc = ((long)probes[i] << 32) | (0x1158L << 16) | (SUPERCALL_KERNELPATCH_VER & 0xFFFFL);
        long ver = syscall(KHUSH_NR_SUPERCALL, key, sc);
        if (ver >= 0x000a00L && ver < 0x01000000L) {
            cached_ver = (uint32_t)ver;
            return cached_ver;
        }
    }
    cached_ver = KP_VER_CODE;
    return cached_ver;
}

static long kp_ver_cmd(const char *key, long cmd)
{
    uint32_t ver = resolve_kp_ver(key);
    return ((long)ver << 32) | (0x1158L << 16) | (cmd & 0xFFFFL);
}

static uint32_t to_kdev(dev_t d)
{
    return (((uint32_t)major(d)) << 20) | ((uint32_t)minor(d) & 0xFFFFFU);
}

static uint32_t uid_to_appid(uint32_t uid)
{
    return (uid < 100000U) ? uid : (uid % 100000U);
}

static int valid_pkg(const char *s)
{
    if (!s || !s[0]) return 0;
    size_t n = 0;
    for (const char *p = s; *p; p++) {
        char c = *p;
        int ok = (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') ||
                 (c >= '0' && c <= '9') || c == '.' || c == '_';
        if (!ok || ++n >= MAX_PKG_LEN) return 0;
    }
    return n > 0;
}

static int valid_path(const char *s)
{
    if (!s || s[0] != '/' || !s[1]) return 0;
    size_t n = 0;
    for (const char *p = s; *p; p++) {
        unsigned char c = (unsigned char)*p;
        if (c <= 0x20 || c >= 0x7F || ++n >= 127) return 0;
    }
    return n >= 2;
}

static int parse_watch_spec(const char *spec, uint32_t *out)
{
    if (!spec || !spec[0]) {
        *out = KHUSH_FLAG_DEFAULT;
        return 0;
    }

    char *end = NULL;
    errno = 0;
    unsigned long num = strtoul(spec, &end, 0);
    if (end && end != spec && *end == '\0' && errno == 0) {
        uint32_t v = (uint32_t)num;
        if (v == 0U) return -1;
        if (v == 1U) *out = KHUSH_PROFILE_IPC_ONLY;
        else if (v == 3U) *out = KHUSH_PROFILE_STANDARD;
        else if (v == 7U) *out = KHUSH_PROFILE_STRICT;
        else {
            uint32_t m = v & KHUSH_FLAG_VALID_MASK;
            if (m == 0U) return -1;
            *out = (m & KHUSH_FLAG_LAYERS_MASK) ? m : (m | KHUSH_FLAG_DEFAULT);
        }
        return 0;
    }

    char copy[64];
    size_t slen = strlen(spec);
    if (slen >= sizeof(copy)) return -1;
    memcpy(copy, spec, slen + 1);

    uint32_t mode = 0, layers = 0;
    int got_tok = 0;
    char *save = NULL;
    for (char *tok = strtok_r(copy, ",", &save); tok; tok = strtok_r(NULL, ",", &save)) {
        got_tok = 1;
        if (strcmp(tok, "allow") == 0 || strcmp(tok, "allowlist") == 0 ||
            strcmp(tok, "iso") == 0 || strcmp(tok, "isolation") == 0) {
            mode = KHUSH_FLAG_ALLOWLIST;
        } else if (strcmp(tok, "deny") == 0 || strcmp(tok, "denylist") == 0 ||
                   strcmp(tok, "selective") == 0) {
            mode = 0;
        } else if (strcmp(tok, "ipc") == 0 || strcmp(tok, "ipc_only") == 0 ||
                   strcmp(tok, "light") == 0) {
            layers = KHUSH_PROFILE_IPC_ONLY;
        } else if (strcmp(tok, "std") == 0 || strcmp(tok, "standard") == 0) {
            layers = KHUSH_PROFILE_STANDARD;
        } else if (strcmp(tok, "strict") == 0) {
            layers = KHUSH_PROFILE_STRICT;
        } else {
            end = NULL;
            errno = 0;
            num = strtoul(tok, &end, 0);
            if (!end || end == tok || *end != '\0' || errno != 0) return -1;
            layers |= ((uint32_t)num & KHUSH_FLAG_LAYERS_MASK);
            mode |= ((uint32_t)num & KHUSH_FLAG_ALLOWLIST);
        }
    }
    if (!got_tok) return -1;
    *out = mode | (layers ? layers : KHUSH_FLAG_DEFAULT);
    return 0;
}

static void format_watch_spec(uint32_t flags, char *out, size_t cap)
{
    uint32_t f = (flags & KHUSH_FLAG_VALID_MASK);
    if ((f & KHUSH_FLAG_LAYERS_MASK) == 0U) f |= KHUSH_FLAG_DEFAULT;
    int is_allow = (f & KHUSH_FLAG_ALLOWLIST) != 0U;
    uint32_t layers = f & KHUSH_FLAG_LAYERS_MASK;

    const char *prof = NULL;
    if (layers == KHUSH_PROFILE_IPC_ONLY) prof = "ipc";
    else if (layers == KHUSH_PROFILE_STANDARD) prof = "standard";
    else if (layers == KHUSH_PROFILE_STRICT) prof = "strict";

    if (!is_allow && layers == KHUSH_PROFILE_STANDARD) {
        out[0] = '\0';
    } else if (is_allow && layers == KHUSH_PROFILE_STANDARD) {
        snprintf(out, cap, "allow");
    } else if (prof) {
        snprintf(out, cap, is_allow ? "allow,%s" : "%s", prof);
    } else {
        snprintf(out, cap, "0x%x", f);
    }
}

static const char *resolve_superkey(char *buf, size_t cap)
{
    const char *env = getenv("KHUSH_SUPERKEY");
    if (env && env[0]) return env;

    FILE *fp = fopen(KHUSH_SUPERKEY_FILE, "r");
    if (fp) {
        if (fgets(buf, (int)cap, fp)) {
            buf[strcspn(buf, "\r\n")] = '\0';
            fclose(fp);
            if (buf[0]) return buf;
        } else {
            fclose(fp);
        }
    }
    return "su";
}

static long send_ctl(const char *key, const char *args, char *out, size_t cap)
{
    if (out && cap > 0) out[0] = '\0';

    struct khush_ctl_req req;
    req.cmd_ptr  = (uint64_t)(uintptr_t)args;
    req.out_ptr  = (uint64_t)(uintptr_t)out;
    req.out_len  = (uint32_t)cap;
    req.reserved = 0U;

    errno = 0;
    long rc = syscall(SYS_reboot, (long)KHUSH_CTL_MAGIC1, (long)KHUSH_CTL_MAGIC2,
                      0L, (long)&req);
    if (rc == 0 || (rc < 0 && errno != EINVAL)) return rc;

    errno = 0;
    rc = prctl(KHUSH_PRCTL_MAGIC, (unsigned long)args, (unsigned long)out,
               (unsigned long)cap, 0);
    if (rc == 0 || (rc < 0 && errno != EINVAL)) return rc;

    return syscall(KHUSH_NR_SUPERCALL, key, kp_ver_cmd(key, SUPERCALL_KPM_CONTROL),
                   KHUSH_MOD_NAME, args, out, (long)cap);
}

static void wait_probe_sync(const char *key)
{
    char out[64];
    for (int i = 0; i < 250; i++) {
        long rc = send_ctl(key, "probe_sync", out, sizeof(out));
        if (rc == 0) return;
        if (rc != -EAGAIN && errno != EAGAIN && strstr(out, "pending") == NULL) return;
        usleep(2000);
    }
}

static int calibrate_kernel_vfs(const char *key)
{
    (void)mkdir(KHUSH_DATA_DIR, 0700);
    int fd1 = open(KHUSH_DATA_DIR, O_RDONLY | O_DIRECTORY);
    if (fd1 < 0) return -1;

    static const char *const cands[] = {
        "/system/bin/sh", "/system/bin/app_process64", "/bin/sh", "/proc/version"
    };
    int fd2 = -1;
    for (size_t i = 0; i < sizeof(cands) / sizeof(cands[0]) && fd2 < 0; i++) {
        fd2 = open(cands[i], O_RDONLY);
    }
    if (fd2 < 0) {
        close(fd1);
        return -1;
    }

    struct stat s1, s2;
    int rc = -1;
    if (fstat(fd1, &s1) == 0 && fstat(fd2, &s2) == 0) {
        char cmd[192], out[128];
        snprintf(cmd, sizeof(cmd), "calib2 %d %u %llu %d %u %llu",
                 fd1, to_kdev(s1.st_dev), (unsigned long long)s1.st_ino,
                 fd2, to_kdev(s2.st_dev), (unsigned long long)s2.st_ino);
        rc = (send_ctl(key, cmd, out, sizeof(out)) == 0) ? 0 : -1;
    }
    close(fd1);
    close(fd2);
    return rc;
}

static int calibrate_kernel_task(const char *key)
{
    long tid = syscall(SYS_gettid);
    if (tid <= 0) return -1;

    (void)syscall(SYS_setresgid, (gid_t)0, (gid_t)31337, (gid_t)0);
    (void)syscall(SYS_setfsuid, (uid_t)31338);
    (void)syscall(SYS_setfsgid, (gid_t)31339);

    char cmd[128], out[128];
    snprintf(cmd, sizeof(cmd), "calib_task %ld 31337 31338 31339", tid);
    long rc = send_ctl(key, cmd, out, sizeof(out));

    (void)syscall(SYS_setresgid, (gid_t)0, (gid_t)0, (gid_t)0);
    (void)syscall(SYS_setfsuid, (uid_t)0);
    (void)syscall(SYS_setfsgid, (gid_t)0);
    return (rc == 0) ? 0 : -1;
}

static int calibrate_kernel_all(const char *key, int force)
{
    int need_vfs = 1, need_task = 1;
    if (!force) {
        char st[512];
        if (send_ctl(key, "status", st, sizeof(st)) == 0) {
            if (strstr(st, "calib=1")) need_vfs = 0;
            if (strstr(st, "tcalib=1")) need_task = 0;
        }
    }
    int rc = 0;
    if (need_vfs && calibrate_kernel_vfs(key) != 0) rc = -1;
    if (need_task) (void)calibrate_kernel_task(key);
    return rc;
}

static uint32_t read_path_igen(const char *path, mode_t mode)
{
    if (!S_ISREG(mode) && !S_ISDIR(mode)) return 0U;
    int fd = open(path, O_RDONLY | O_NOFOLLOW | O_CLOEXEC | O_NONBLOCK);
    if (fd < 0) return 0U;
    long gen = 0;
    int rc = ioctl(fd, KHUSH_FS_IOC_GETVERSION, &gen);
    close(fd);
    return (rc == 0 && (uint32_t)gen != 0U) ? (uint32_t)gen : 0U;
}

static void push_path_ino(const char *key, const char *path, uint32_t owner_appid, int iso_only)
{
    struct stat st;
    if (lstat(path, &st) != 0) return;
    uint32_t gen = read_path_igen(path, st.st_mode);
    char cmd[160], out[64];
    if (owner_appid || iso_only || gen) {
        snprintf(cmd, sizeof(cmd), "ino %u %llu %u %d %u",
                 to_kdev(st.st_dev), (unsigned long long)st.st_ino,
                 owner_appid, iso_only ? 1 : 0, gen);
    } else {
        snprintf(cmd, sizeof(cmd), "ino %u %llu",
                 to_kdev(st.st_dev), (unsigned long long)st.st_ino);
    }
    (void)send_ctl(key, cmd, out, sizeof(out));
}

static int is_all_digits(const char *s)
{
    if (!s || !s[0]) return 0;
    for (const char *p = s; *p; p++) {
        if (*p < '0' || *p > '9') return 0;
    }
    return 1;
}

static void load_user_ids(void)
{
    g_user_id_count = 0;
    int have_zero = 0;
    DIR *d = opendir("/data/user");
    if (d) {
        struct dirent *de;
        while ((de = readdir(d)) != NULL && g_user_id_count < MAX_USER_IDS) {
            if (!is_all_digits(de->d_name) || strlen(de->d_name) >= sizeof(g_user_ids[0])) continue;
            if (strcmp(de->d_name, "0") == 0) have_zero = 1;
            snprintf(g_user_ids[g_user_id_count++], sizeof(g_user_ids[0]), "%s", de->d_name);
        }
        closedir(d);
    }
    if (!have_zero && g_user_id_count < MAX_USER_IDS) {
        snprintf(g_user_ids[g_user_id_count++], sizeof(g_user_ids[0]), "0");
    }
}

static void push_pkg_inos(const char *key, const char *pkg, uint32_t owner_appid, int iso_only)
{
    char path[256];
    snprintf(path, sizeof(path), "/data/data/%.95s", pkg);
    push_path_ino(key, path, owner_appid, iso_only);
    snprintf(path, sizeof(path), "/data/misc/profiles/ref/%.95s", pkg);
    push_path_ino(key, path, owner_appid, iso_only);

    static const char *const user_fmts[] = {
        "/data/user/%s/%.95s",
        "/data/user_de/%s/%.95s",
        "/data/misc/profiles/cur/%s/%.95s",
        "/data/media/%s/Android/data/%.95s",
        "/data/media/%s/Android/obb/%.95s",
        "/data/media/%s/Android/media/%.95s",
        "/storage/emulated/%s/Android/data/%.95s",
        "/storage/emulated/%s/Android/obb/%.95s",
        "/storage/emulated/%s/Android/media/%.95s"
    };
    for (int u = 0; u < g_user_id_count; u++) {
        for (size_t i = 0; i < sizeof(user_fmts) / sizeof(user_fmts[0]); i++) {
            snprintf(path, sizeof(path), user_fmts[i], g_user_ids[u], pkg);
            push_path_ino(key, path, owner_appid, iso_only);
        }
    }
}

static int find_pkg_idx_len(const char *pkg, size_t plen)
{
    if (plen == 0 || plen >= MAX_PKG_LEN) return -1;
    for (int i = 0; i < g_pkg_count; i++) {
        if (strlen(g_pkgs[i].pkg) == plen && memcmp(g_pkgs[i].pkg, pkg, plen) == 0) {
            return i;
        }
    }
    return -1;
}

static int upsert_pkg(const char *pkg, uint32_t uid, uint8_t add_flags)
{
    if (!valid_pkg(pkg)) return -1;
    int idx = find_pkg_idx_len(pkg, strlen(pkg));
    if (idx >= 0) {
        if (uid && g_pkgs[idx].uid == 0U) g_pkgs[idx].uid = uid;
        g_pkgs[idx].flags |= add_flags;
        return idx;
    }
    if (g_pkg_count >= MAX_PKGS) return -1;
    if (g_pkg_count >= g_pkg_cap) {
        int ncap = g_pkg_cap ? (g_pkg_cap * 2) : 512;
        if (ncap > MAX_PKGS) ncap = MAX_PKGS;
        struct pkg_uid *nb = realloc(g_pkgs, (size_t)ncap * sizeof(*nb));
        if (!nb) return -1;
        g_pkgs = nb;
        g_pkg_cap = ncap;
    }
    idx = g_pkg_count++;
    snprintf(g_pkgs[idx].pkg, sizeof(g_pkgs[idx].pkg), "%s", pkg);
    g_pkgs[idx].uid = uid;
    g_pkgs[idx].flags = add_flags;
    return idx;
}

static int match_dname_pkg(const char *dname, uint32_t *owner_appid_out, int *iso_only_out)
{
    const char *end = dname;
    while (*end && *end != '-' && *end != '=') end++;
    size_t plen = (size_t)(end - dname);
    if (plen < 3 || plen >= MAX_PKG_LEN) return 0;
    int idx = find_pkg_idx_len(dname, plen);
    if (idx < 0) return 0;
    uint8_t fl = g_pkgs[idx].flags;
    if ((fl & (PKG_F_HIDDEN | PKG_F_PUSHED)) == (PKG_F_HIDDEN | PKG_F_PUSHED)) {
        *owner_appid_out = uid_to_appid(g_pkgs[idx].uid);
        *iso_only_out = 0;
        return 1;
    }
    if (fl & PKG_F_ISO) {
        *owner_appid_out = uid_to_appid(g_pkgs[idx].uid);
        *iso_only_out = 1;
        return 1;
    }
    return 0;
}

static void push_data_app_inos(const char *key)
{
    DIR *d = opendir("/data/app");
    if (!d) return;
    struct dirent *de;
    char path[640];
    while ((de = readdir(d)) != NULL) {
        if (de->d_name[0] == '.') continue;
        if (strncmp(de->d_name, "~~", 2) == 0) {
            char sub[320];
            snprintf(sub, sizeof(sub), "/data/app/%s", de->d_name);
            DIR *sd = opendir(sub);
            if (!sd) continue;
            struct dirent *sde;
            while ((sde = readdir(sd)) != NULL) {
                if (sde->d_name[0] == '.') continue;
                uint32_t appid = 0;
                int iso_only = 0;
                if (match_dname_pkg(sde->d_name, &appid, &iso_only)) {
                    snprintf(path, sizeof(path), "%s/%s", sub, sde->d_name);
                    push_path_ino(key, path, appid, iso_only);
                }
            }
            closedir(sd);
        } else {
            uint32_t appid = 0;
            int iso_only = 0;
            if (match_dname_pkg(de->d_name, &appid, &iso_only)) {
                snprintf(path, sizeof(path), "/data/app/%s", de->d_name);
                push_path_ino(key, path, appid, iso_only);
            }
        }
    }
    closedir(d);
}

static void push_hidepath_inos(const char *key, const char *hp)
{
    push_path_ino(key, hp, 0U, 0);
    char mirror[512];
    if (strncmp(hp, "/sdcard/", 8) == 0) {
        for (int u = 0; u < g_user_id_count; u++) {
            snprintf(mirror, sizeof(mirror), "/data/media/%.15s/%.127s", g_user_ids[u], hp + 8);
            push_path_ino(key, mirror, 0U, 0);
            snprintf(mirror, sizeof(mirror), "/storage/emulated/%.15s/%.127s", g_user_ids[u], hp + 8);
            push_path_ino(key, mirror, 0U, 0);
        }
    } else if (strncmp(hp, "/storage/emulated/", 18) == 0) {
        snprintf(mirror, sizeof(mirror), "/data/media/%.127s", hp + 18);
        push_path_ino(key, mirror, 0U, 0);
    } else if (strncmp(hp, "/data/media/", 12) == 0) {
        snprintf(mirror, sizeof(mirror), "/storage/emulated/%.127s", hp + 12);
        push_path_ino(key, mirror, 0U, 0);
    }
}

static void drain_line_tail(FILE *fp, const char *buf)
{
    if (!strchr(buf, '\n')) {
        int ch;
        while ((ch = fgetc(fp)) != '\n' && ch != EOF) {}
    }
}

static void load_packages(void)
{
    g_pkg_count = 0;
    FILE *fp = fopen(KHUSH_PACKAGES_LIST, "r");
    if (!fp) return;

    char line[2048];
    while (fgets(line, sizeof(line), fp) && g_pkg_count < MAX_PKGS) {
        drain_line_tail(fp, line);
        char pkg[MAX_PKG_LEN];
        char ddir[128], seinfo[96];
        unsigned int uid = 0, dbg = 0;
        seinfo[0] = '\0';
        int n = sscanf(line, "%95s %u %u %127s %95s", pkg, &uid, &dbg, ddir, seinfo);
        if (n >= 2 && uid >= 10000U && valid_pkg(pkg)) {
            uint8_t fl = 0;
            if (seinfo[0] && (strstr(seinfo, "platform") || strstr(seinfo, "priv") ||
                              strstr(seinfo, "system"))) {
                fl |= PKG_F_SEINFO_SYS;
            }
            (void)upsert_pkg(pkg, uid, fl);
        }
    }
    fclose(fp);
}

static uint32_t lookup_uid(const char *pkg)
{
    int idx = find_pkg_idx_len(pkg, strlen(pkg));
    return (idx >= 0) ? g_pkgs[idx].uid : 0U;
}

static int scan_pm_list_cmd(const char *cmd, uint8_t add_flags)
{
    FILE *p = popen(cmd, "r");
    if (!p) return 0;
    int cnt = 0;
    char line[512];
    while (fgets(line, sizeof(line), p)) {
        if (strncmp(line, "package:", 8) != 0) continue;
        char *pkg = line + 8;
        char *sp = pkg;
        while (*sp && *sp != ' ' && *sp != '\t' && *sp != '\r' && *sp != '\n') sp++;
        char *rest = (*sp) ? (sp + 1) : sp;
        *sp = '\0';
        if (!valid_pkg(pkg)) continue;
        uint32_t uid = 0;
        const char *u = strstr(rest, "uid:");
        if (u) uid = (uint32_t)strtoul(u + 4, NULL, 10);
        if (upsert_pkg(pkg, uid, add_flags) >= 0) cnt++;
    }
    pclose(p);
    return cnt;
}

static void mark_webview_provider_allowed(void)
{
    for (int i = 0; i < g_pkg_count; i++) {
        const char *p = g_pkgs[i].pkg;
        if (strcmp(p, "com.google.android.webview") == 0 ||
            strcmp(p, "com.android.webview") == 0 ||
            strncmp(p, "com.google.android.trichromelibrary", 35) == 0) {
            g_pkgs[i].flags |= (PKG_F_ALLOW | PKG_F_SYSTEM);
        }
    }
    static const char *const cmds[] = {
        "cmd webviewupdate dump 2>/dev/null",
        "dumpsys webviewupdate 2>/dev/null"
    };
    for (size_t c = 0; c < 2; c++) {
        FILE *p = popen(cmds[c], "r");
        if (!p) continue;
        int found = 0;
        char line[512];
        while (fgets(line, sizeof(line), p)) {
            const char *m = strstr(line, "Current WebView package");
            if (!m) m = strstr(line, "Preferred WebView package");
            if (!m) continue;
            const char *colon = strchr(m, ':');
            if (!colon) continue;
            const char *s = colon + 1;
            while (*s == ' ' || *s == '\t' || *s == '(') s++;
            char pkg[MAX_PKG_LEN];
            size_t len = 0;
            while (s[len] && s[len] != ',' && s[len] != ')' && s[len] != ' ' &&
                   s[len] != '\t' && s[len] != '\r' && s[len] != '\n' && len + 1 < sizeof(pkg)) {
                pkg[len] = s[len];
                len++;
            }
            pkg[len] = '\0';
            if (valid_pkg(pkg) && strchr(pkg, '.') != NULL) {
                (void)upsert_pkg(pkg, 0U, PKG_F_ALLOW | PKG_F_SYSTEM);
                found = 1;
            }
        }
        pclose(p);
        if (found) return;
    }
}

static void enrich_allowlist_packages(void)
{
    int sys_cnt = 0;
    for (int attempt = 0; attempt < 3 && sys_cnt == 0; attempt++) {
        if (attempt > 0) usleep(250000);
        sys_cnt = scan_pm_list_cmd("cmd package list packages -s -U 2>/dev/null", PKG_F_SYSTEM);
    }
    if (sys_cnt == 0) {
        for (int i = 0; i < g_pkg_count; i++) {
            if (g_pkgs[i].flags & PKG_F_SEINFO_SYS) g_pkgs[i].flags |= PKG_F_SYSTEM;
        }
    }
    int user_cnt = 0;
    for (int attempt = 0; attempt < 3 && user_cnt == 0; attempt++) {
        if (attempt > 0 && sys_cnt == 0) usleep(250000);
        user_cnt = scan_pm_list_cmd("cmd package list packages -3 -U 2>/dev/null", PKG_F_USER);
        if (sys_cnt > 0) break; /* 0 third-party apps is valid when pm responded for -s */
    }
    mark_webview_provider_allowed();

    for (int i = 0; i < g_pkg_count; i++) {
        uint8_t fl = g_pkgs[i].flags;
        if (fl & (PKG_F_SYSTEM | PKG_F_ALLOW | PKG_F_HIDDEN)) continue;
        uint32_t app_id = uid_to_appid(g_pkgs[i].uid);
        if (app_id < 10000U || app_id >= 20000U) continue;
        if (sys_cnt == 0 && user_cnt == 0) continue; /* pm offline at early boot; avoid breaking system apps */
        if (user_cnt > 0 && !(fl & PKG_F_USER) && sys_cnt == 0) continue;
        g_pkgs[i].flags |= PKG_F_ISO;
    }
}

static void count_intent_matches(const char *cmd, uint32_t *hidden_out, uint32_t *iso_out)
{
    *hidden_out = 0;
    *iso_out = 0;
    FILE *p = popen(cmd, "r");
    if (!p) return;
    char line[512];
    while (fgets(line, sizeof(line), p)) {
        const char *s = line;
        while (*s == ' ' || *s == '\t') s++;
        const char *slash = strchr(s, '/');
        if (!slash || slash == s) continue;
        size_t plen = (size_t)(slash - s);
        int idx = find_pkg_idx_len(s, plen);
        if (idx < 0) continue;
        if ((g_pkgs[idx].flags & (PKG_F_HIDDEN | PKG_F_PUSHED)) == (PKG_F_HIDDEN | PKG_F_PUSHED)) {
            (*hidden_out)++;
            (*iso_out)++;
        } else if (g_pkgs[idx].flags & PKG_F_ISO) {
            (*iso_out)++;
        }
    }
    pclose(p);
}

static uint64_t fnv1a_update(uint64_t h, const void *data, size_t n)
{
    const uint8_t *p = (const uint8_t *)data;
    for (size_t i = 0; i < n; i++) {
        h ^= (uint64_t)p[i];
        h *= 1099511628211ULL;
    }
    return h;
}

static uint64_t fnv1a_str(const char *s)
{
    return fnv1a_update(14695981039346656037ULL, s, strlen(s));
}

static int ref_hash_contains(const uint64_t *refs, int cnt, uint64_t kh)
{
    for (int i = 0; i < cnt; i++) {
        if (refs[i] == kh) return 1;
    }
    return 0;
}

static const char *parse_watch_line(char *spec, uint32_t *wf_out)
{
    uint32_t wf = KHUSH_FLAG_DEFAULT;
    char *col = strchr(spec, ':');
    if (col) {
        *col = '\0';
        if (parse_watch_spec(col + 1, &wf) != 0) wf = KHUSH_FLAG_DEFAULT;
    }
    if (!valid_pkg(spec)) return NULL;
    *wf_out = wf;
    return spec;
}

static int compute_reload_fingerprint(uint64_t *fp_out, int *has_watch_out)
{
    uint64_t h = 14695981039346656037ULL;
    int watch_cnt = 0, any_allowlist = 0, ref_cnt = 0;
    uint64_t refs[MAX_REF_PKGS];

    FILE *fp = fopen(KHUSH_POLICY_FILE, "r");
    if (fp) {
        char line[MAX_LINE];
        while (fgets(line, sizeof(line), fp)) {
            line[strcspn(line, "\r\n")] = '\0';
            if (!line[0] || line[0] == '#') continue;
            h = fnv1a_update(h, line, strlen(line) + 1);
            const char *pkg = NULL;
            if (strncmp(line, "watch=", 6) == 0) {
                uint32_t wf = KHUSH_FLAG_DEFAULT;
                pkg = parse_watch_line(line + 6, &wf);
                if (pkg) {
                    watch_cnt++;
                    if (wf & KHUSH_FLAG_ALLOWLIST) any_allowlist = 1;
                }
            } else if (strncmp(line, "hide=", 5) == 0 && valid_pkg(line + 5)) {
                pkg = line + 5;
            } else if (strncmp(line, "allow=", 6) == 0 && valid_pkg(line + 6)) {
                pkg = line + 6;
            }
            if (pkg && ref_cnt < MAX_REF_PKGS) {
                uint64_t kh = fnv1a_str(pkg);
                if (!ref_hash_contains(refs, ref_cnt, kh)) refs[ref_cnt++] = kh;
            }
        }
        fclose(fp);
    }

    uint64_t uid_mix = 0ULL;
    if (watch_cnt > 0) {
        FILE *pfp = fopen(KHUSH_PACKAGES_LIST, "r");
        if (pfp) {
            char line[2048];
            while (fgets(line, sizeof(line), pfp)) {
                drain_line_tail(pfp, line);
                char pkg[MAX_PKG_LEN];
                unsigned int uid = 0;
                if (sscanf(line, "%95s %u", pkg, &uid) != 2 || uid < 10000U || !valid_pkg(pkg))
                    continue;
                uint64_t kh = fnv1a_str(pkg);
                if (any_allowlist || ref_hash_contains(refs, ref_cnt, kh)) {
                    uid_mix ^= fnv1a_update(kh, line, strlen(line));
                }
            }
            fclose(pfp);
        }
        struct stat da_st;
        if (stat("/data/app", &da_st) == 0) {
            uint64_t mt[2] = { (uint64_t)da_st.st_mtim.tv_sec, (uint64_t)da_st.st_mtim.tv_nsec };
            uid_mix ^= fnv1a_update(0xcbf29ce484222325ULL, mt, sizeof(mt));
        }
    }

    h = fnv1a_update(h, &uid_mix, sizeof(uid_mix));
    *fp_out = h;
    if (has_watch_out) *has_watch_out = (watch_cnt > 0);
    return 0;
}

static int read_reload_stamp(uint64_t *stamp_out)
{
    FILE *fp = fopen(KHUSH_STAMP_FILE, "r");
    if (!fp) return -1;
    unsigned long long v = 0;
    int ok = (fscanf(fp, "%llx", &v) == 1);
    fclose(fp);
    if (!ok) return -1;
    *stamp_out = (uint64_t)v;
    return 0;
}

static void write_reload_stamp(uint64_t stamp)
{
    int fd = open(KHUSH_STAMP_FILE, O_WRONLY | O_CREAT | O_TRUNC | O_CLOEXEC, 0600);
    if (fd < 0) return;
    char buf[32];
    int n = snprintf(buf, sizeof(buf), "%016llx\n", (unsigned long long)stamp);
    if (n > 0 && write(fd, buf, (size_t)n) < 0) {}
    close(fd);
}

static int apply_codes_fp(const char *key, FILE *fp)
{
    char out[256], line[256], pending_intent_ext[256], pending_uri_flat[256], pending_sdk[64];
    pending_intent_ext[0] = '\0';
    pending_uri_flat[0] = '\0';
    pending_sdk[0] = '\0';
    int started = 0, use_tx = 0, sent_sdk = 0, n = 0;
    while (fgets(line, sizeof(line), fp)) {
        line[strcspn(line, "\r\n")] = '\0';
        if (strncmp(line, "code ", 5) == 0) {
            if (!started) {
                if (send_ctl(key, "codes_begin", out, sizeof(out)) == 0) {
                    use_tx = 1;
                } else {
                    (void)send_ctl(key, "reset_codes", out, sizeof(out));
                }
                started = 1;
                if (pending_intent_ext[0]) {
                    (void)send_ctl(key, pending_intent_ext, out, sizeof(out));
                    pending_intent_ext[0] = '\0';
                }
                if (pending_uri_flat[0]) {
                    (void)send_ctl(key, pending_uri_flat, out, sizeof(out));
                    pending_uri_flat[0] = '\0';
                }
                if (pending_sdk[0]) {
                    if (send_ctl(key, pending_sdk, out, sizeof(out)) == 0) sent_sdk = 1;
                    pending_sdk[0] = '\0';
                }
            }
            if (send_ctl(key, line, out, sizeof(out)) == 0) n++;
        } else if (strncmp(line, "intent_ext ", 11) == 0) {
            if (started) (void)send_ctl(key, line, out, sizeof(out));
            else snprintf(pending_intent_ext, sizeof(pending_intent_ext), "%s", line);
        } else if (strncmp(line, "uri_flat ", 9) == 0) {
            if (started) (void)send_ctl(key, line, out, sizeof(out));
            else snprintf(pending_uri_flat, sizeof(pending_uri_flat), "%s", line);
        } else if (strncmp(line, "sdk ", 4) == 0) {
            if (started) {
                if (send_ctl(key, line, out, sizeof(out)) == 0) sent_sdk = 1;
            } else {
                snprintf(pending_sdk, sizeof(pending_sdk), "%.63s", line);
            }
        }
    }
    if (use_tx) {
        if (n > 0) {
            if (send_ctl(key, "codes_commit", out, sizeof(out)) != 0) {
                (void)send_ctl(key, "codes_abort", out, sizeof(out));
                return 0;
            }
        } else {
            (void)send_ctl(key, "codes_abort", out, sizeof(out));
        }
    }
    if (n > 0 && !sent_sdk) {
        char sdk_prop[32];
        getprop_val("ro.build.version.sdk", sdk_prop, sizeof(sdk_prop));
        char *endp = NULL;
        unsigned long sv = strtoul(sdk_prop, &endp, 10);
        if (endp && endp != sdk_prop && *endp == '\0' && sv >= 29UL && sv <= 99UL) {
            char scmd[32];
            snprintf(scmd, sizeof(scmd), "sdk %lu", sv);
            (void)send_ctl(key, scmd, out, sizeof(out));
        }
    }
    return n;
}

static int apply_codes(const char *key, const char *path)
{
    int use_stdin = (strcmp(path, "-") == 0);
    FILE *fp = use_stdin ? stdin : fopen(path, "r");
    if (!fp) {
        fprintf(stderr, "open %s: %s\n", path, strerror(errno));
        return 1;
    }
    int n = apply_codes_fp(key, fp);
    if (!use_stdin) fclose(fp);
    printf("applied_codes=%d\n", n);
    return n > 0 ? 0 : 1;
}

static pid_t find_proc_by_name(const char *target)
{
    DIR *d = opendir("/proc");
    if (!d) return -1;
    struct dirent *de;
    pid_t found = -1;
    while ((de = readdir(d)) != NULL) {
        if (!is_all_digits(de->d_name)) continue;
        char path[64];
        snprintf(path, sizeof(path), "/proc/%.15s/cmdline", de->d_name);
        int fd = open(path, O_RDONLY | O_CLOEXEC);
        if (fd < 0) continue;
        char buf[128];
        ssize_t n = read(fd, buf, sizeof(buf) - 1);
        close(fd);
        if (n <= 0) continue;
        buf[n] = '\0';
        if (strcmp(buf, target) == 0) {
            found = (pid_t)strtol(de->d_name, NULL, 10);
            break;
        }
    }
    closedir(d);
    return found;
}

#define RES_ENV_MAX 32

struct res_env {
    char  *items[RES_ENV_MAX];
    int    count;
    size_t bcp_len;
};

static int is_allowed_android_env(const char *k, size_t klen)
{
    static const char *const allow[] = {
        "BOOTCLASSPATH", "DEX2OATBOOTCLASSPATH", "SYSTEMSERVERCLASSPATH",
        "STANDALONE_SYSTEMSERVER_JARS", "ANDROID_ROOT", "ANDROID_DATA",
        "ANDROID_STORAGE", "ANDROID_ART_ROOT", "ANDROID_I18N_ROOT",
        "ANDROID_TZDATA_ROOT", "ANDROID_ASSETS", "ANDROID_BOOTLOGO",
        "EXTERNAL_STORAGE"
    };
    for (size_t i = 0; i < sizeof(allow) / sizeof(allow[0]); i++) {
        if (strlen(allow[i]) == klen && memcmp(k, allow[i], klen) == 0) return 1;
    }
    return 0;
}

static void res_env_put(struct res_env *e, const char *kv, int overwrite)
{
    const char *eq = strchr(kv, '=');
    if (!eq || eq == kv) return;
    size_t klen = (size_t)(eq - kv);
    for (int i = 0; i < e->count; i++) {
        if (strncmp(e->items[i], kv, klen) == 0 && e->items[i][klen] == '=') {
            if (!overwrite) return;
            char *dup = strdup(kv);
            if (!dup) return;
            free(e->items[i]);
            e->items[i] = dup;
            if (klen == 13 && memcmp(kv, "BOOTCLASSPATH", 13) == 0)
                e->bcp_len = strlen(eq + 1);
            return;
        }
    }
    if (e->count + 3 >= RES_ENV_MAX) return;
    char *dup = strdup(kv);
    if (!dup) return;
    e->items[e->count++] = dup;
    if (klen == 13 && memcmp(kv, "BOOTCLASSPATH", 13) == 0)
        e->bcp_len = strlen(eq + 1);
}

static void res_env_load_proc(struct res_env *e, pid_t pid)
{
    if (pid <= 0) return;
    char path[64];
    snprintf(path, sizeof(path), "/proc/%d/environ", (int)pid);
    int fd = open(path, O_RDONLY | O_CLOEXEC);
    if (fd < 0) return;
    size_t cap = 65536U;
    char *buf = malloc(cap);
    if (!buf) { close(fd); return; }
    size_t used = 0;
    while (used + 1 < cap) {
        ssize_t n = read(fd, buf + used, cap - 1 - used);
        if (n < 0) {
            if (errno == EINTR) continue;
            break;
        }
        if (n == 0) break;
        used += (size_t)n;
    }
    close(fd);
    buf[used] = '\0';
    for (size_t pos = 0; pos < used; ) {
        const char *entry = buf + pos;
        size_t elen = strlen(entry);
        pos += elen + 1;
        const char *eq = strchr(entry, '=');
        if (!eq || eq == entry || !eq[1]) continue;
        if (is_allowed_android_env(entry, (size_t)(eq - entry)))
            res_env_put(e, entry, 0);
    }
    free(buf);
}

static void res_env_load_rc(struct res_env *e, const char *rc_path)
{
    FILE *fp = fopen(rc_path, "r");
    if (!fp) return;
    char *line = malloc(8192U);
    if (!line) { fclose(fp); return; }
    while (fgets(line, 8192, fp)) {
        line[strcspn(line, "\r\n")] = '\0';
        char *p = line;
        while (*p == ' ' || *p == '\t') p++;
        if (strncmp(p, "export", 6) != 0 || (p[6] != ' ' && p[6] != '\t')) continue;
        p += 6;
        while (*p == ' ' || *p == '\t') p++;
        char *k = p;
        while (*p && *p != ' ' && *p != '\t') p++;
        if (!*p || p == k) continue;
        size_t klen = (size_t)(p - k);
        *p++ = '\0';
        while (*p == ' ' || *p == '\t') p++;
        if (!*p || !is_allowed_android_env(k, klen)) continue;
        size_t vlen = strlen(p);
        char *kv = malloc(klen + 1 + vlen + 1);
        if (kv) {
            memcpy(kv, k, klen);
            kv[klen] = '=';
            memcpy(kv + klen + 1, p, vlen + 1);
            res_env_put(e, kv, 0);
            free(kv);
        }
    }
    free(line);
    fclose(fp);
}

static void res_env_free(struct res_env *e)
{
    for (int i = 0; i < e->count; i++) free(e->items[i]);
    e->count = 0;
}

static uint64_t read_mntns_ino(pid_t pid)
{
    char path[64];
    if (pid <= 0) snprintf(path, sizeof(path), "/proc/self/ns/mnt");
    else snprintf(path, sizeof(path), "/proc/%d/ns/mnt", (int)pid);
    struct stat st;
    return (stat(path, &st) == 0) ? (uint64_t)st.st_ino : 0ULL;
}

static void enter_android_mntns(pid_t zpid, pid_t sspid)
{
    pid_t cands[3] = { zpid, sspid, 1 };
    uint64_t cur = read_mntns_ino(0);
    for (int i = 0; i < 3; i++) {
        if (cands[i] <= 0) continue;
        uint64_t tgt = read_mntns_ino(cands[i]);
        if (tgt != 0ULL && tgt != cur) {
            char nspath[64];
            snprintf(nspath, sizeof(nspath), "/proc/%d/ns/mnt", (int)cands[i]);
            int fd = open(nspath, O_RDONLY | O_CLOEXEC);
            if (fd >= 0) {
                if (syscall(SYS_setns, fd, CLONE_NEWNS) == 0) {
                    if (chdir("/") != 0) {}
                    cur = tgt;
                }
                close(fd);
            }
        }
        if (access("/apex/com.android.art/lib64/libnativeloader.so", R_OK) == 0 &&
            access("/linkerconfig/ld.config.txt", R_OK) == 0)
            return;
    }
}

static void build_apex_ld_path(char *out, size_t cap)
{
    int pos = snprintf(out, cap,
        "LD_LIBRARY_PATH=/apex/com.android.art/lib64:"
        "/apex/com.android.runtime/lib64/bionic:"
        "/apex/com.android.i18n/lib64:"
        "/apex/com.android.conscrypt/lib64");
    if (pos < 0 || (size_t)pos >= cap) return;

    DIR *d = opendir("/apex");
    if (d) {
        struct dirent *de;
        while ((de = readdir(d)) != NULL) {
            if (strncmp(de->d_name, "com.android.art@", 16) != 0 &&
                strncmp(de->d_name, "com.android.runtime@", 20) != 0)
                continue;
            char sub[256];
            snprintf(sub, sizeof(sub), "/apex/%.127s/lib64", de->d_name);
            if (access(sub, X_OK) == 0 && (size_t)pos + strlen(sub) + 2 < cap)
                pos += snprintf(out + pos, cap - (size_t)pos, ":%s", sub);
        }
        closedir(d);
    }
    if ((size_t)pos + 64 < cap)
        snprintf(out + pos, cap - (size_t)pos,
                 ":/system/lib64:/system_ext/lib64:/product/lib64:/vendor/lib64");
}

static int stage_dex_copy(const char *src, const char *dst)
{
    (void)mkdir(KHUSH_DATA_DIR, 0700);
    (void)chmod(KHUSH_DATA_DIR, 0700);
    int sfd = open(src, O_RDONLY | O_CLOEXEC);
    if (sfd < 0) return -1;

    char tmp[320];
    snprintf(tmp, sizeof(tmp), "%s.tmp.%d", dst, (int)getpid());
    (void)unlink(tmp);
    int dfd = open(tmp, O_WRONLY | O_CREAT | O_EXCL | O_NOFOLLOW | O_CLOEXEC, 0600);
    if (dfd < 0) { close(sfd); return -1; }
    char buf[4096];
    int err = 0;
    for (;;) {
        ssize_t n = read(sfd, buf, sizeof(buf));
        if (n < 0) {
            if (errno == EINTR) continue;
            err = 1;
            break;
        }
        if (n == 0) break;
        ssize_t off = 0;
        while (off < n) {
            ssize_t w = write(dfd, buf + off, (size_t)(n - off));
            if (w < 0) {
                if (errno == EINTR) continue;
                err = 1;
                break;
            }
            if (w == 0) { err = 1; break; }
            off += w;
        }
        if (err) break;
    }
    close(sfd);
    if (!err && fchmod(dfd, 0400) != 0) err = 1;
    if (close(dfd) != 0) err = 1;
    if (err || rename(tmp, dst) != 0) {
        (void)unlink(tmp);
        return -1;
    }
    return 0;
}

static int run_resolver_attempt(const char *key, const char *prog, int is_dvm,
                                int use_ns, int use_ld_path,
                                pid_t zpid, pid_t sspid,
                                const char *dex_path, const char *alt_dex,
                                const struct res_env *base_env)
{
    int pfd[2];
    if (pipe(pfd) != 0) return 0;

    pid_t pid = fork();
    if (pid < 0) {
        close(pfd[0]);
        close(pfd[1]);
        return 0;
    }
    if (pid == 0) {
        close(pfd[0]);
        (void)dup2(pfd[1], STDOUT_FILENO);
        close(pfd[1]);
        (void)alarm(15);

        if (use_ns) enter_android_mntns(zpid, sspid);

        if (access(prog, X_OK) != 0) {
            fprintf(stderr, "resolver skip (unexecutable): %s\n", prog);
            _exit(127);
        }

        const char *use_dex = dex_path;
        if (access(use_dex, R_OK) != 0 && alt_dex && access(alt_dex, R_OK) == 0)
            use_dex = alt_dex;

        char *envp[RES_ENV_MAX + 4];
        int ec = 0;
        for (int i = 0; i < base_env->count && ec < RES_ENV_MAX; i++)
            envp[ec++] = base_env->items[i];

        char cp_buf[384];
        snprintf(cp_buf, sizeof(cp_buf), "CLASSPATH=%s", use_dex);
        envp[ec++] = cp_buf;

        char ld_buf[1024];
        if (use_ld_path) {
            build_apex_ld_path(ld_buf, sizeof(ld_buf));
            envp[ec++] = ld_buf;
        }
        envp[ec] = NULL;

        if (is_dvm) {
            char *av[6] = {
                (char *)prog, "-cp", (char *)use_dex,
                "com.rabehx.khush.AidlCodeResolver", NULL, NULL
            };
            execve(prog, av, envp);
        } else {
            char *av[5] = {
                (char *)prog, "/system/bin",
                "com.rabehx.khush.AidlCodeResolver", NULL, NULL
            };
            execve(prog, av, envp);
        }
        fprintf(stderr, "execve %s failed: %s\n", prog, strerror(errno));
        _exit(127);
    }

    close(pfd[1]);
    FILE *fp = fdopen(pfd[0], "r");
    int applied = 0;
    if (fp) {
        applied = apply_codes_fp(key, fp);
        fclose(fp);
    } else {
        close(pfd[0]);
    }
    int st = 0;
    (void)waitpid(pid, &st, 0);
    return applied;
}

static int cmd_resolve_codes(const char *key, const char *dex_arg)
{
    char dex_buf[256];
    const char *dex_path = dex_arg;
    if (!dex_path || !dex_path[0]) {
        ssize_t n = readlink("/proc/self/exe", dex_buf, sizeof(dex_buf) - 1);
        if (n > 0) {
            dex_buf[n] = '\0';
            char *slash = strrchr(dex_buf, '/');
            if (slash) {
                snprintf(slash + 1, sizeof(dex_buf) - (size_t)(slash + 1 - dex_buf),
                         "khush-resolver.dex");
                dex_path = dex_buf;
            }
        }
        if (!dex_path || access(dex_path, R_OK) != 0)
            dex_path = "/data/adb/modules/khush/bin/khush-resolver.dex";
    }
    (void)chmod(dex_path, 0444);
    if (access(dex_path, R_OK) != 0) {
        fprintf(stderr, "resolver dex missing: %s\n", dex_path);
        printf("applied_codes=0\n");
        return 1;
    }

    pid_t zpid = find_proc_by_name("zygote64");
    pid_t sspid = find_proc_by_name("system_server");
    if (zpid <= 0) zpid = find_proc_by_name("zygote");

    struct res_env env;
    memset(&env, 0, sizeof(env));
    res_env_load_proc(&env, zpid);
    res_env_load_proc(&env, sspid);
    if (env.bcp_len == 0) {
        res_env_load_rc(&env, "/init.environ.rc");
        if (zpid > 0) {
            char rc_alt[64];
            snprintf(rc_alt, sizeof(rc_alt), "/proc/%d/root/init.environ.rc", (int)zpid);
            res_env_load_rc(&env, rc_alt);
        }
        if (env.bcp_len == 0) res_env_load_rc(&env, "/proc/1/root/init.environ.rc");
    }
    res_env_put(&env, "PATH=/product/bin:/apex/com.android.runtime/bin:/apex/com.android.art/bin:/system_ext/bin:/system/bin:/system/xbin:/odm/bin:/vendor/bin", 0);
    res_env_put(&env, "ANDROID_ROOT=/system", 0);
    res_env_put(&env, "ANDROID_DATA=/data", 0);
    res_env_put(&env, "ANDROID_STORAGE=/storage", 0);
    res_env_put(&env, "ANDROID_ART_ROOT=/apex/com.android.art", 0);
    res_env_put(&env, "ANDROID_I18N_ROOT=/apex/com.android.i18n", 0);
    res_env_put(&env, "ANDROID_TZDATA_ROOT=/apex/com.android.tzdata", 0);
    res_env_put(&env, "ANDROID_ASSETS=/system/app", 0);

    /* Remove any legacy world-writable staging file; stage only inside root-owned 0700 KHUSH_DATA_DIR. */
    (void)unlink("/data/local/tmp/.khush_resolver.dex");
    static const char alt_dex[] = KHUSH_DATA_DIR "/.khush_resolver.dex";
    int staged = 0;
    uint64_t ns_self = read_mntns_ino(0);
    uint64_t ns_1 = read_mntns_ino(1);
    uint64_t ns_z = (zpid > 0) ? read_mntns_ino(zpid) : 0ULL;
    if ((ns_1 != 0ULL && ns_self != ns_1) || (ns_z != 0ULL && ns_self != ns_z)) {
        if (stage_dex_copy(dex_path, alt_dex) == 0) staged = 1;
    }

    static const struct {
        const char *prog;
        int         is_dvm;
        int         use_ns;
        int         use_ld;
    } plan[] = {
        { "/system/bin/app_process64",         0, 1, 0 },
        { "/system/bin/app_process64",         0, 1, 1 },
        { "/apex/com.android.art/bin/dalvikvm64", 1, 1, 0 },
        { "/apex/com.android.art/bin/dalvikvm64", 1, 1, 1 },
        { "/system/bin/app_process64",         0, 0, 1 },
        { "/system/bin/app_process",           0, 1, 0 },
        { "/apex/com.android.art/bin/dalvikvm",   1, 1, 0 },
    };

    int applied = 0;
    for (size_t i = 0; i < sizeof(plan) / sizeof(plan[0]); i++) {
        applied = run_resolver_attempt(key, plan[i].prog, plan[i].is_dvm,
                                       plan[i].use_ns, plan[i].use_ld,
                                       zpid, sspid, dex_path,
                                       staged ? alt_dex : NULL, &env);
        if (applied > 0) break;
    }

    if (staged) (void)unlink(alt_dex);

    if (applied <= 0) {
        int art_self = (access("/apex/com.android.art/lib64/libnativeloader.so", R_OK) == 0);
        int lcfg_self = (access("/linkerconfig/ld.config.txt", R_OK) == 0);
        int art_1 = (access("/proc/1/root/apex/com.android.art/lib64/libnativeloader.so", R_OK) == 0);
        int lcfg_1 = (access("/proc/1/root/linkerconfig/ld.config.txt", R_OK) == 0);
        fprintf(stderr, "diag: ns_self=%llu ns_1=%llu zpid=%d ns_z=%llu art_self=%d art_1=%d lcfg_self=%d lcfg_1=%d bcp=%zu\n",
                (unsigned long long)ns_self, (unsigned long long)ns_1,
                (int)zpid, (unsigned long long)ns_z,
                art_self, art_1, lcfg_self, lcfg_1, env.bcp_len);
    }

    res_env_free(&env);
    printf("applied_codes=%d\n", applied);
    return applied > 0 ? 0 : 1;
}

static int pkg_has_residual_dir(const char *pkg)
{
    struct stat st;
    char p[256];
    snprintf(p, sizeof(p), "/data/data/%.95s", pkg);
    if (lstat(p, &st) == 0) return 1;
    snprintf(p, sizeof(p), "/data/user_de/0/%.95s", pkg);
    if (lstat(p, &st) == 0) return 1;
    for (int u = 0; u < g_user_id_count; u++) {
        if (strcmp(g_user_ids[u], "0") != 0) {
            snprintf(p, sizeof(p), "/data/user/%.15s/%.95s", g_user_ids[u], pkg);
            if (lstat(p, &st) == 0) return 1;
            snprintf(p, sizeof(p), "/data/user_de/%.15s/%.95s", g_user_ids[u], pkg);
            if (lstat(p, &st) == 0) return 1;
        }
        snprintf(p, sizeof(p), "/data/media/%.15s/Android/data/%.95s", g_user_ids[u], pkg);
        if (lstat(p, &st) == 0) return 1;
        snprintf(p, sizeof(p), "/data/media/%.15s/Android/obb/%.95s", g_user_ids[u], pkg);
        if (lstat(p, &st) == 0) return 1;
    }
    return 0;
}

static int reload_policy_locked(const char *key)
{
    load_packages();
    int installed_pkg_count = g_pkg_count;
    load_user_ids();
    (void)calibrate_kernel_all(key, 0);

    char out[256];
    if (send_ctl(key, "tx_begin", out, sizeof(out)) != 0) {
        fprintf(stderr, "kernel backend unreachable\n");
        free_packages();
        return 1;
    }

    uint64_t fp_hash = 0;
    (void)compute_reload_fingerprint(&fp_hash, NULL);

    FILE *fp = fopen(KHUSH_POLICY_FILE, "r");
    if (!fp) {
        (void)send_ctl(key, "tx_commit", out, sizeof(out));
        wait_probe_sync(key);
        write_reload_stamp(fp_hash);
        free_packages();
        printf("watched=0 hidden=0 allowed=0 iso=0 paths=0\n");
        return 0;
    }
    (void)chmod(KHUSH_POLICY_FILE, 0600);

    int any_allowlist = 0;
    int need_vfs_ino = 0;
    char line[MAX_LINE];
    while (fgets(line, sizeof(line), fp)) {
        drain_line_tail(fp, line);
        line[strcspn(line, "\r\n")] = '\0';
        if (!line[0] || line[0] == '#') continue;
        if (strncmp(line, "watch=", 6) == 0) {
            uint32_t wf = KHUSH_FLAG_DEFAULT;
            if (parse_watch_line(line + 6, &wf)) {
                if (wf & KHUSH_FLAG_ALLOWLIST) any_allowlist = 1;
                if (wf & (KHUSH_FLAG_VFS_STAT | KHUSH_FLAG_VFS_DENTS)) need_vfs_ino = 1;
            }
        } else if (strncmp(line, "hide=", 5) == 0 && valid_pkg(line + 5)) {
            (void)upsert_pkg(line + 5, 0U, PKG_F_HIDDEN);
        } else if (strncmp(line, "allow=", 6) == 0 && valid_pkg(line + 6)) {
            (void)upsert_pkg(line + 6, 0U, PKG_F_ALLOW);
        }
    }
    rewind(fp);

    if (any_allowlist) {
        enrich_allowlist_packages();
    }

    int watches = 0, hides = 0, skipped_uninstalled = 0, allows = 0, iso_cnt = 0, paths = 0;
    uint32_t apps_hidden = 0, iso_total = 0;
    while (fgets(line, sizeof(line), fp)) {
        drain_line_tail(fp, line);
        line[strcspn(line, "\r\n")] = '\0';
        if (!line[0] || line[0] == '#') continue;

        if (strncmp(line, "watch=", 6) == 0) {
            uint32_t wflags = KHUSH_FLAG_DEFAULT;
            const char *pkg = parse_watch_line(line + 6, &wflags);
            if (!pkg) continue;
            uint32_t uid = lookup_uid(pkg);
            if (uid >= 10000U) {
                char cmd[192];
                snprintf(cmd, sizeof(cmd), "watch %u %u %.95s", uid, wflags, pkg);
                if (send_ctl(key, cmd, out, sizeof(out)) == 0) watches++;
            }
        } else if (strncmp(line, "allow=", 6) == 0) {
            const char *pkg = line + 6;
            if (!valid_pkg(pkg)) continue;
            int idx = find_pkg_idx_len(pkg, strlen(pkg));
            if (idx >= 0 && (g_pkgs[idx].flags & PKG_F_HIDDEN)) continue;
            uint32_t uid = (idx >= 0) ? g_pkgs[idx].uid : 0U;
            char cmd[192];
            snprintf(cmd, sizeof(cmd), "allow %.95s %u", pkg, uid);
            if (send_ctl(key, cmd, out, sizeof(out)) == 0) {
                allows++;
                if (idx >= 0) g_pkgs[idx].flags |= PKG_F_PUSHED;
            }
        } else if (strncmp(line, "hidepath=", 9) == 0) {
            const char *hp = line + 9;
            if (!valid_path(hp)) continue;
            char cmd[192];
            snprintf(cmd, sizeof(cmd), "hidepath %.127s", hp);
            if (send_ctl(key, cmd, out, sizeof(out)) == 0) {
                paths++;
                if (need_vfs_ino) push_hidepath_inos(key, hp);
            }
        }
    }
    fclose(fp);

    /* Push hidden packages in priority order so large imported blacklists (e.g. HMA 500+ entries)
     * never evict actually-installed packages from the kernel table:
     *   1) Installed packages (uid >= 10000)
     *   2) Uninstalled packages that still have residual directories on disk
     *   3) Remaining uninstalled hide= entries up to kernel capacity (254) so recently
     *      uninstalled apps are also scrubbed from getChangedPackages() with 0 drops. */
    const int k_max_hidden = 254;
    for (int i = 0; i < g_pkg_count; i++) {
        if (!(g_pkgs[i].flags & PKG_F_HIDDEN) || g_pkgs[i].uid < 10000U) continue;
        char cmd[192];
        snprintf(cmd, sizeof(cmd), "hide %u %.95s", g_pkgs[i].uid, g_pkgs[i].pkg);
        if (send_ctl(key, cmd, out, sizeof(out)) == 0) {
            hides++;
            apps_hidden++;
            g_pkgs[i].flags |= PKG_F_PUSHED;
            if (need_vfs_ino) push_pkg_inos(key, g_pkgs[i].pkg, uid_to_appid(g_pkgs[i].uid), 0);
        }
    }
    for (int i = 0; i < g_pkg_count && hides < k_max_hidden; i++) {
        uint8_t fl = g_pkgs[i].flags;
        if (!(fl & PKG_F_HIDDEN) || (fl & PKG_F_PUSHED)) continue;
        if (installed_pkg_count > 0 && !pkg_has_residual_dir(g_pkgs[i].pkg)) continue;
        char cmd[192];
        snprintf(cmd, sizeof(cmd), "hide 0 %.95s", g_pkgs[i].pkg);
        if (send_ctl(key, cmd, out, sizeof(out)) == 0) {
            hides++;
            g_pkgs[i].flags |= PKG_F_PUSHED;
            if (need_vfs_ino) push_pkg_inos(key, g_pkgs[i].pkg, 0U, 0);
        }
    }
    for (int i = 0; i < g_pkg_count; i++) {
        uint8_t fl = g_pkgs[i].flags;
        if (!(fl & PKG_F_HIDDEN) || (fl & PKG_F_PUSHED)) continue;
        if (hides >= k_max_hidden) {
            skipped_uninstalled++;
            continue;
        }
        char cmd[192];
        snprintf(cmd, sizeof(cmd), "hide 0 %.95s", g_pkgs[i].pkg);
        if (send_ctl(key, cmd, out, sizeof(out)) == 0) {
            hides++;
            g_pkgs[i].flags |= PKG_F_PUSHED;
        }
    }

    if (any_allowlist) {
        for (int i = 0; i < g_pkg_count; i++) {
            uint8_t fl = g_pkgs[i].flags;
            if ((fl & (PKG_F_SYSTEM | PKG_F_ALLOW)) && !(fl & (PKG_F_HIDDEN | PKG_F_PUSHED))) {
                char cmd[192];
                snprintf(cmd, sizeof(cmd), "allow %.95s %u", g_pkgs[i].pkg, g_pkgs[i].uid);
                if (send_ctl(key, cmd, out, sizeof(out)) == 0) {
                    allows++;
                    g_pkgs[i].flags |= PKG_F_PUSHED;
                }
            } else if (fl & PKG_F_ISO) {
                iso_total++;
                char cmd[192];
                snprintf(cmd, sizeof(cmd), "iso_pkg %.95s", g_pkgs[i].pkg);
                if (send_ctl(key, cmd, out, sizeof(out)) == 0) iso_cnt++;
                if (need_vfs_ino) {
                    push_pkg_inos(key, g_pkgs[i].pkg, uid_to_appid(g_pkgs[i].uid), 1);
                }
            }
        }
    }

    if (need_vfs_ino && (hides > 0 || iso_total > 0)) {
        push_data_app_inos(key);
    }

    uint32_t lc = 0, bc = 0, iso_lc = 0, iso_bc = 0;
    if (hides > 0 || iso_total > 0) {
        count_intent_matches(
            "cmd package query-activities --brief -a android.intent.action.MAIN -c android.intent.category.LAUNCHER 2>/dev/null",
            &lc, &iso_lc);
        count_intent_matches(
            "cmd package query-receivers --brief -a android.intent.action.BOOT_COMPLETED 2>/dev/null",
            &bc, &iso_bc);
    }

    uint32_t iso_apps = apps_hidden + iso_total;
    char ccmd[128];
    snprintf(ccmd, sizeof(ccmd), "counts %u %u %u %u %u %u",
             apps_hidden, lc, bc, iso_apps, iso_lc, iso_bc);
    (void)send_ctl(key, ccmd, out, sizeof(out));
    (void)send_ctl(key, "tx_commit", out, sizeof(out));
    wait_probe_sync(key);
    write_reload_stamp(fp_hash);

    if (skipped_uninstalled > 0) {
        printf("watched=%d hidden=%d skipped=%d allowed=%d iso=%d paths=%d launcher=%u boot=%u\n",
               watches, hides, skipped_uninstalled, allows, iso_cnt, paths, lc, bc);
    } else {
        printf("watched=%d hidden=%d allowed=%d iso=%d paths=%d launcher=%u boot=%u\n",
               watches, hides, allows, iso_cnt, paths, lc, bc);
    }
    free_packages();
    return 0;
}

static int reload_policy(const char *key)
{
    int lfd = acquire_policy_lock();
    int rc = reload_policy_locked(key);
    release_policy_lock(lfd);
    return rc;
}

static int is_watch_daemon_pid(pid_t pid)
{
    if (pid <= 1 || pid == getpid()) return 0;
    char path[64];
    snprintf(path, sizeof(path), "/proc/%d/cmdline", (int)pid);
    int fd = open(path, O_RDONLY | O_CLOEXEC);
    if (fd < 0) return 0;
    char buf[256];
    ssize_t n = read(fd, buf, sizeof(buf) - 1);
    close(fd);
    if (n <= 0) return 0;
    buf[n] = '\0';

    int has_ctl = 0, has_daemon = 0;
    for (ssize_t pos = 0; pos < n; pos += (ssize_t)strlen(buf + pos) + 1) {
        const char *tok = buf + pos;
        if (strstr(tok, "khush-ctl") != NULL) has_ctl = 1;
        if (strcmp(tok, "watch-daemon") == 0) has_daemon = 1;
    }
    return has_ctl && has_daemon;
}

static int run_watch_daemon(const char *key)
{
    int dn = open("/dev/null", O_RDONLY);
    if (dn >= 0) {
        if (dn != STDIN_FILENO) {
            (void)dup2(dn, STDIN_FILENO);
            close(dn);
        }
    }
    (void)setsid();
    if (chdir("/") != 0) {}

    int ino_fd = inotify_init1(IN_CLOEXEC);
    if (ino_fd < 0) {
        fprintf(stderr, "inotify_init1: %s\n", strerror(errno));
        return 1;
    }
    (void)mkdir(KHUSH_DATA_DIR, 0700);
    FILE *pfp = fopen(KHUSH_DATA_DIR "/watch.pid", "r");
    if (pfp) {
        pid_t old_pid = 0;
        if (fscanf(pfp, "%d", &old_pid) == 1 && is_watch_daemon_pid(old_pid)) {
            (void)kill(old_pid, SIGTERM);
        }
        fclose(pfp);
    }
    int pfd_w = open(KHUSH_DATA_DIR "/watch.pid", O_WRONLY | O_CREAT | O_TRUNC | O_CLOEXEC, 0600);
    if (pfd_w >= 0) {
        char pbuf[32];
        int plen = snprintf(pbuf, sizeof(pbuf), "%d\n", (int)getpid());
        if (plen > 0 && write(pfd_w, pbuf, (size_t)plen) < 0) {}
        close(pfd_w);
        (void)chmod(KHUSH_DATA_DIR "/watch.pid", 0600);
    }

    const uint32_t sys_mask = IN_MOVED_TO | IN_CLOSE_WRITE | IN_CREATE;
    const uint32_t pol_mask = IN_MOVED_TO | IN_CLOSE_WRITE | IN_CREATE;
    int wd_sys = inotify_add_watch(ino_fd, "/data/system", sys_mask);
    int wd_pol = inotify_add_watch(ino_fd, KHUSH_DATA_DIR, pol_mask);
    if (wd_sys < 0 && wd_pol < 0) {
        close(ino_fd);
        return 1;
    }

    uint8_t evbuf[4096];
    for (;;) {
        ssize_t n = read(ino_fd, evbuf, sizeof(evbuf));
        if (n < 0) {
            if (errno == EINTR) continue;
            break;
        }
        int need_check = 0;
        for (ssize_t off = 0; off < n; ) {
            const struct inotify_event *ev = (const struct inotify_event *)(evbuf + off);
            if (ev->mask & IN_IGNORED) {
                if (ev->wd == wd_sys) wd_sys = inotify_add_watch(ino_fd, "/data/system", sys_mask);
                if (ev->wd == wd_pol) {
                    (void)mkdir(KHUSH_DATA_DIR, 0700);
                    wd_pol = inotify_add_watch(ino_fd, KHUSH_DATA_DIR, pol_mask);
                }
            }
            if (ev->len > 0 &&
                ((ev->wd == wd_sys && strcmp(ev->name, "packages.list") == 0) ||
                 (ev->wd == wd_pol && strcmp(ev->name, "policy.conf") == 0))) {
                need_check = 1;
            }
            off += (ssize_t)(sizeof(struct inotify_event) + ev->len);
        }
        if (need_check) {
            sleep(1);
            struct pollfd pfd = { .fd = ino_fd, .events = POLLIN, .revents = 0 };
            while (poll(&pfd, 1, 0) > 0 && (pfd.revents & POLLIN)) {
                ssize_t dn_r = read(ino_fd, evbuf, sizeof(evbuf));
                if (dn_r < 0 && errno == EINTR) continue;
                if (dn_r <= 0) break;
            }
            uint64_t cur_fp = 0, saved_fp = 0;
            (void)compute_reload_fingerprint(&cur_fp, NULL);
            if (read_reload_stamp(&saved_fp) == 0 && saved_fp == cur_fp) {
                continue;
            }
            (void)reload_policy(key);
        }
    }
    close(ino_fd);
    return 0;
}

static int policy_edit_locked(const char *prefix, const char *val, const char *spec,
                              int add, int is_path)
{
    if (is_path ? !valid_path(val) : !valid_pkg(val)) {
        fprintf(stderr, "invalid value: %s\n", val ? val : "");
        return 1;
    }

    char canonical_spec[64];
    canonical_spec[0] = '\0';
    int replace_spec = 0;
    if (add && spec) {
        uint32_t wf = 0;
        if (parse_watch_spec(spec, &wf) != 0) {
            fprintf(stderr, "invalid mode/spec: %s\n", spec);
            return 1;
        }
        format_watch_spec(wf, canonical_spec, sizeof(canonical_spec));
        replace_spec = 1;
    }

    (void)mkdir(KHUSH_DATA_DIR, 0700);
    int tmp_fd = open(KHUSH_POLICY_TMP, O_WRONLY | O_CREAT | O_TRUNC | O_CLOEXEC, 0600);
    if (tmp_fd < 0) {
        fprintf(stderr, "write %s: %s\n", KHUSH_POLICY_TMP, strerror(errno));
        return 1;
    }
    FILE *out_fp = fdopen(tmp_fd, "w");
    if (!out_fp) {
        close(tmp_fd);
        (void)unlink(KHUSH_POLICY_TMP);
        return 1;
    }

    size_t plen = strlen(prefix);
    size_t vlen = strlen(val);
    int found = 0, werr = 0;

    FILE *in_fp = fopen(KHUSH_POLICY_FILE, "r");
    if (in_fp) {
        char buf[MAX_LINE];
        while (fgets(buf, sizeof(buf), in_fp)) {
            drain_line_tail(in_fp, buf);
            buf[strcspn(buf, "\r\n")] = '\0';
            if (!buf[0]) continue;
            int match = 0;
            if (strncmp(buf, prefix, plen) == 0) {
                const char *cur = buf + plen;
                if (strncmp(cur, val, vlen) == 0 &&
                    (cur[vlen] == '\0' || (!is_path && cur[vlen] == ':'))) {
                    match = 1;
                }
            }
            if (match) {
                found = 1;
                if (!add) continue;
                if (replace_spec) {
                    int r = canonical_spec[0]
                          ? fprintf(out_fp, "%s%s:%s\n", prefix, val, canonical_spec)
                          : fprintf(out_fp, "%s%s\n", prefix, val);
                    if (r < 0) { werr = 1; break; }
                    continue;
                }
            }
            if (fprintf(out_fp, "%s\n", buf) < 0) { werr = 1; break; }
        }
        fclose(in_fp);
    }

    if (!werr && add && !found) {
        int r = (replace_spec && canonical_spec[0])
              ? fprintf(out_fp, "%s%s:%s\n", prefix, val, canonical_spec)
              : fprintf(out_fp, "%s%s\n", prefix, val);
        if (r < 0) werr = 1;
    }

    if (!werr && fflush(out_fp) != 0) werr = 1;
    if (!werr) (void)fsync(fileno(out_fp));
    if (fclose(out_fp) != 0) werr = 1;
    if (werr) {
        fprintf(stderr, "write %s: %s\n", KHUSH_POLICY_TMP, strerror(errno));
        (void)unlink(KHUSH_POLICY_TMP);
        return 1;
    }
    (void)chmod(KHUSH_POLICY_TMP, 0600);
    if (rename(KHUSH_POLICY_TMP, KHUSH_POLICY_FILE) != 0) {
        fprintf(stderr, "rename %s -> %s: %s\n", KHUSH_POLICY_TMP, KHUSH_POLICY_FILE, strerror(errno));
        (void)unlink(KHUSH_POLICY_TMP);
        return 1;
    }
    return 0;
}

static int policy_edit_and_reload(const char *key, const char *prefix, const char *val,
                                  const char *spec, int add, int is_path)
{
    int lfd = acquire_policy_lock();
    int rc = policy_edit_locked(prefix, val, spec, add, is_path);
    if (rc == 0) rc = reload_policy_locked(key);
    release_policy_lock(lfd);
    return rc;
}

static int list_packages_json(void)
{
    load_packages();
    putchar('[');
    for (int i = 0; i < g_pkg_count; i++) {
        if (i > 0) putchar(',');
        printf("{\"pkg\":\"%s\",\"uid\":%u}", g_pkgs[i].pkg, g_pkgs[i].uid);
    }
    puts("]");
    free_packages();
    return 0;
}

static int dump_policy(void)
{
    FILE *fp = fopen(KHUSH_POLICY_FILE, "r");
    if (!fp) return 0;
    char buf[256];
    while (fgets(buf, sizeof(buf), fp)) fputs(buf, stdout);
    fclose(fp);
    return 0;
}

#ifndef SYS_init_module
#define SYS_init_module 105
#endif

static int open_kmsg_end(void)
{
    int fd = open("/dev/kmsg", O_RDONLY | O_NONBLOCK);
    if (fd >= 0) (void)lseek(fd, 0, SEEK_END);
    return fd;
}

static size_t drain_kmsg(int fd, char *dst, size_t cap)
{
    if (fd < 0 || !dst || cap < 2) return 0;
    size_t used = 0;
    char rec[4096];
    while (used + 2 < cap) {
        ssize_t n = read(fd, rec, sizeof(rec) - 1);
        if (n < 0) {
            if (errno == EPIPE || errno == EINTR) continue;
            break;
        }
        if (n == 0) break;
        size_t copy = (size_t)n;
        if (copy > cap - 2 - used) copy = cap - 2 - used;
        memcpy(dst + used, rec, copy);
        used += copy;
        if (used > 0 && dst[used - 1] != '\n') dst[used++] = '\n';
    }
    dst[used] = '\0';
    return used;
}

static int extract_required_vermagic(const char *kmsg, char *out, size_t cap)
{
    static const char prefix[] = "version magic '";
    static const char sep[]    = "' should be '";
    if (!kmsg || !out || cap < 16) return 0;
    int found = 0;
    const char *p = kmsg;
    while ((p = strstr(p, prefix)) != NULL) {
        p += sizeof(prefix) - 1;
        const char *s = strstr(p, sep);
        if (!s) break;
        s += sizeof(sep) - 1;
        const char *e = strchr(s, '\'');
        if (!e) break;
        size_t n = (size_t)(e - s);
        if (n > 0 && n < cap) {
            memcpy(out, s, n);
            out[n] = '\0';
            found = 1;
        }
        p = e + 1;
    }
    return found;
}

static int read_small_file(const char *path, char *buf, size_t cap)
{
    int fd = open(path, O_RDONLY);
    if (fd < 0) return -1;
    ssize_t n = read(fd, buf, cap - 1);
    close(fd);
    if (n <= 0) return -1;
    buf[n] = '\0';
    return (int)n;
}

static void write_small_file(const char *path, const char *s)
{
    int fd = open(path, O_WRONLY);
    if (fd < 0) return;
    if (write(fd, s, strlen(s)) < 0) {}
    close(fd);
}

static int validate_elf64(const uint8_t *buf, size_t len)
{
    if (!buf || len < sizeof(Elf64_Ehdr)) return 0;
    const Elf64_Ehdr *eh = (const Elf64_Ehdr *)buf;
    if (memcmp(eh->e_ident, ELFMAG, SELFMAG) != 0) return 0;
    if (eh->e_ident[EI_CLASS] != ELFCLASS64 || eh->e_ident[EI_DATA] != ELFDATA2LSB) return 0;
    if (eh->e_shentsize != sizeof(Elf64_Shdr) || eh->e_shnum == 0) return 0;
    if (eh->e_shoff > len || (size_t)eh->e_shnum > (len - eh->e_shoff) / sizeof(Elf64_Shdr))
        return 0;
    if (eh->e_shstrndx >= eh->e_shnum) return 0;
    const Elf64_Shdr *shdrs = (const Elf64_Shdr *)(buf + eh->e_shoff);
    const Elf64_Shdr *shstr = &shdrs[eh->e_shstrndx];
    return !(shstr->sh_offset > len || shstr->sh_size > len - shstr->sh_offset);
}

struct undef_sym_ref {
    uint32_t    idx;
    const char *name;
    Elf64_Addr  addr;
    int         quality;
};

static int is_global_ksym_type(char c)
{
    return c == 'T' || c == 'W' || c == 'D' || c == 'B' || c == 'R' || c == 'V';
}

static volatile sig_atomic_t g_kptr_restore_active;
static char g_kptr_saved_val[16];
static size_t g_kptr_saved_len;

static void restore_kptr_signal_handler(int sig)
{
    if (g_kptr_restore_active && g_kptr_saved_len > 0) {
        int fd = open("/proc/sys/kernel/kptr_restrict", O_WRONLY);
        if (fd >= 0) {
            if (write(fd, g_kptr_saved_val, g_kptr_saved_len) < 0) {}
            close(fd);
        }
        g_kptr_restore_active = 0;
    }
    signal(sig, SIG_DFL);
    raise(sig);
}

static void bind_elf_kallsyms(uint8_t *buf, size_t len)
{
    if (!validate_elf64(buf, len)) return;
    const Elf64_Ehdr *eh = (const Elf64_Ehdr *)buf;
    const Elf64_Shdr *shdrs = (const Elf64_Shdr *)(buf + eh->e_shoff);

    const Elf64_Shdr *symtab_sh = NULL;
    for (uint16_t i = 0; i < eh->e_shnum; i++) {
        if (shdrs[i].sh_type == SHT_SYMTAB) { symtab_sh = &shdrs[i]; break; }
    }
    if (!symtab_sh || symtab_sh->sh_entsize != sizeof(Elf64_Sym)) return;
    if (symtab_sh->sh_offset > len || symtab_sh->sh_size > len - symtab_sh->sh_offset) return;
    if (symtab_sh->sh_link >= eh->e_shnum) return;

    const Elf64_Shdr *strtab_sh = &shdrs[symtab_sh->sh_link];
    if (strtab_sh->sh_offset > len || strtab_sh->sh_size > len - strtab_sh->sh_offset) return;

    Elf64_Sym *syms = (Elf64_Sym *)(buf + symtab_sh->sh_offset);
    size_t sym_cnt = symtab_sh->sh_size / sizeof(Elf64_Sym);
    const char *strtab = (const char *)(buf + strtab_sh->sh_offset);
    size_t strtab_sz = strtab_sh->sh_size;

    struct undef_sym_ref refs[256];
    int ref_cnt = 0;
    for (size_t i = 1; i < sym_cnt && ref_cnt < 256; i++) {
        if (syms[i].st_shndx != SHN_UNDEF) continue;
        if (syms[i].st_name == 0 || syms[i].st_name >= strtab_sz) continue;
        const char *name = strtab + syms[i].st_name;
        if (!name[0]) continue;
        refs[ref_cnt++] = (struct undef_sym_ref){ (uint32_t)i, name, 0, 0 };
    }
    if (ref_cnt == 0) return;

    char saved_kptr[16];
    int lowered_kptr = 0;
    struct sigaction old_int, old_term;
    if (read_small_file("/proc/sys/kernel/kptr_restrict", saved_kptr, sizeof(saved_kptr)) > 0) {
        long cur_v = strtol(saved_kptr, NULL, 10);
        if (cur_v >= 2L) {
            size_t slen = strlen(saved_kptr);
            if (slen >= sizeof(g_kptr_saved_val)) slen = sizeof(g_kptr_saved_val) - 1;
            memcpy(g_kptr_saved_val, saved_kptr, slen);
            g_kptr_saved_val[slen] = '\0';
            g_kptr_saved_len = slen;
            struct sigaction sa;
            memset(&sa, 0, sizeof(sa));
            sa.sa_handler = restore_kptr_signal_handler;
            (void)sigaction(SIGINT, &sa, &old_int);
            (void)sigaction(SIGTERM, &sa, &old_term);
            g_kptr_restore_active = 1;
            write_small_file("/proc/sys/kernel/kptr_restrict", "1");
            lowered_kptr = 1;
        }
    }

    FILE *fp = fopen("/proc/kallsyms", "r");
    if (fp) {
        int exact_remaining = ref_cnt;
        char line[512];
        while (exact_remaining > 0 && fgets(line, sizeof(line), fp)) {
            char *endp = NULL;
            unsigned long long addr = strtoull(line, &endp, 16);
            if (!endp || endp == line || addr == 0ULL) continue;
            while (*endp == ' ' || *endp == '\t') endp++;
            char sym_type = *endp;
            if (!sym_type) continue;
            while (*endp && *endp != ' ' && *endp != '\t') endp++;
            while (*endp == ' ' || *endp == '\t') endp++;
            char *sym = endp;
            while (*endp && *endp != ' ' && *endp != '\t' && *endp != '\r' && *endp != '\n')
                endp++;
            char saved_c = *endp;
            *endp = '\0';
            if (saved_c == ' ' || saved_c == '\t') {
                char *q = endp + 1;
                while (*q == ' ' || *q == '\t') q++;
                if (*q == '[') break;
            }
            if (!is_global_ksym_type(sym_type)) continue;

            int matched_exact = 0;
            for (int i = 0; i < ref_cnt; i++) {
                if (refs[i].quality < 2 && strcmp(sym, refs[i].name) == 0) {
                    refs[i].addr = (Elf64_Addr)addr;
                    refs[i].quality = 2;
                    exact_remaining--;
                    matched_exact = 1;
                    break;
                }
            }
            if (matched_exact) continue;

            char *cut = strchr(sym, '$');
            char *llvm = strstr(sym, ".llvm.");
            if (llvm && (!cut || llvm < cut)) cut = llvm;
            if (cut) {
                *cut = '\0';
                for (int i = 0; i < ref_cnt; i++) {
                    if (refs[i].quality < 1 && strcmp(sym, refs[i].name) == 0) {
                        refs[i].addr = (Elf64_Addr)addr;
                        refs[i].quality = 1;
                        break;
                    }
                }
            }
        }
        fclose(fp);
    }

    if (lowered_kptr) {
        write_small_file("/proc/sys/kernel/kptr_restrict", saved_kptr);
        g_kptr_restore_active = 0;
        (void)sigaction(SIGINT, &old_int, NULL);
        (void)sigaction(SIGTERM, &old_term, NULL);
    }

    for (int i = 0; i < ref_cnt; i++) {
        if (refs[i].quality > 0) {
            syms[refs[i].idx].st_shndx = SHN_ABS;
            syms[refs[i].idx].st_value = refs[i].addr;
        }
    }
}

static size_t append_vermagic(uint8_t *dst, size_t pos, const char *req_vm)
{
    size_t rlen = strlen(req_vm);
    memcpy(dst + pos, "vermagic=", 9);
    memcpy(dst + pos + 9, req_vm, rlen);
    dst[pos + 9 + rlen] = '\0';
    return pos + 10 + rlen;
}

static int patch_elf_vermagic(uint8_t **bufp, size_t *lenp, const char *req_vermagic)
{
    uint8_t *buf = *bufp;
    size_t len = *lenp;
    if (!validate_elf64(buf, len) || !req_vermagic || !req_vermagic[0]) return -1;

    const Elf64_Ehdr *eh = (const Elf64_Ehdr *)buf;
    const Elf64_Shdr *shdrs = (const Elf64_Shdr *)(buf + eh->e_shoff);
    const char *shstr = (const char *)(buf + shdrs[eh->e_shstrndx].sh_offset);
    size_t shstr_sz = shdrs[eh->e_shstrndx].sh_size;

    int mi_idx = -1;
    for (uint16_t i = 0; i < eh->e_shnum; i++) {
        if (shdrs[i].sh_name < shstr_sz && strcmp(shstr + shdrs[i].sh_name, ".modinfo") == 0) {
            mi_idx = (int)i;
            break;
        }
    }
    if (mi_idx < 0) return -1;

    size_t old_off = shdrs[mi_idx].sh_offset;
    size_t old_sz  = shdrs[mi_idx].sh_size;
    size_t align   = shdrs[mi_idx].sh_addralign;
    if (old_off > len || old_sz > len - old_off) return -1;
    if (align == 0 || (align & (align - 1)) != 0) align = 1;

    uint8_t *new_mi = malloc(old_sz + strlen(req_vermagic) + 26);
    if (!new_mi) return -1;

    size_t new_sz = 0, pos = 0;
    int replaced = 0;
    const uint8_t *old_mi = buf + old_off;
    while (pos < old_sz) {
        while (pos < old_sz && old_mi[pos] == '\0') pos++;
        if (pos >= old_sz) break;
        size_t start = pos;
        while (pos < old_sz && old_mi[pos] != '\0') pos++;
        size_t elen = pos - start;
        if (elen >= 9 && memcmp(old_mi + start, "vermagic=", 9) == 0) {
            if (!replaced) {
                new_sz = append_vermagic(new_mi, new_sz, req_vermagic);
                replaced = 1;
            }
        } else {
            memcpy(new_mi + new_sz, old_mi + start, elen);
            new_sz += elen;
            new_mi[new_sz++] = '\0';
        }
    }
    if (!replaced) new_sz = append_vermagic(new_mi, new_sz, req_vermagic);

    size_t new_off = (len + align - 1) & ~(align - 1);
    size_t new_len = new_off + new_sz;
    uint8_t *nbuf = realloc(buf, new_len);
    if (!nbuf) {
        free(new_mi);
        return -1;
    }
    if (new_off > len) memset(nbuf + len, 0, new_off - len);
    memcpy(nbuf + new_off, new_mi, new_sz);
    free(new_mi);

    Elf64_Ehdr *neh = (Elf64_Ehdr *)nbuf;
    Elf64_Shdr *nshdrs = (Elf64_Shdr *)(nbuf + neh->e_shoff);
    nshdrs[mi_idx].sh_offset = (Elf64_Off)new_off;
    nshdrs[mi_idx].sh_size   = (Elf64_Xword)new_sz;

    *bufp = nbuf;
    *lenp = new_len;
    return 0;
}

static int try_init_module(const uint8_t *buf, size_t len, int *err_out)
{
    errno = 0;
    long rc = syscall(SYS_init_module, buf, (unsigned long)len, "");
    if (rc == 0 || errno == EEXIST) return 1;
    *err_out = errno;
    return 0;
}

static int try_patched_vermagic(const uint8_t *orig_buf, size_t orig_len,
                                const char *req_vm, int *err_out)
{
    uint8_t *work = malloc(orig_len);
    if (!work) return 0;
    memcpy(work, orig_buf, orig_len);
    size_t work_len = orig_len;
    int ok = 0;
    if (patch_elf_vermagic(&work, &work_len, req_vm) == 0)
        ok = try_init_module(work, work_len, err_out);
    free(work);
    return ok;
}

static int cmd_insmod(const char *path)
{
    int fd = open(path, O_RDONLY);
    if (fd < 0) {
        fprintf(stderr, "insmod open %s: %s\n", path, strerror(errno));
        return 1;
    }
    struct stat st;
    if (fstat(fd, &st) != 0 || st.st_size <= 0 || st.st_size > 16 * 1024 * 1024) {
        close(fd);
        fprintf(stderr, "insmod stat %s failed\n", path);
        return 1;
    }
    size_t len = (size_t)st.st_size;
    uint8_t *buf = malloc(len);
    if (!buf) {
        close(fd);
        return 1;
    }
    for (size_t got = 0; got < len; ) {
        ssize_t n = read(fd, buf + got, len - got);
        if (n < 0) {
            if (errno == EINTR) continue;
            free(buf);
            close(fd);
            fprintf(stderr, "insmod read %s failed\n", path);
            return 1;
        }
        if (n == 0) {
            free(buf);
            close(fd);
            fprintf(stderr, "insmod read %s truncated\n", path);
            return 1;
        }
        got += (size_t)n;
    }
    close(fd);

    bind_elf_kallsyms(buf, len);

    char saved_devkmsg[32];
    int toggled_devkmsg = 0;
    if (read_small_file("/proc/sys/kernel/printk_devkmsg",
                        saved_devkmsg, sizeof(saved_devkmsg)) > 0 &&
        strncmp(saved_devkmsg, "off", 3) == 0) {
        write_small_file("/proc/sys/kernel/printk_devkmsg", "on\n");
        toggled_devkmsg = 1;
    }

    int kfd = open_kmsg_end();
    int err1 = 0, ok = 0;
    char kmsg[16384];
    kmsg[0] = '\0';

    if (try_init_module(buf, len, &err1)) {
        ok = 1;
        goto out;
    }

    (void)drain_kmsg(kfd, kmsg, sizeof(kmsg));
    char req_vm[256];
    int got_vm = extract_required_vermagic(kmsg, req_vm, sizeof(req_vm));
    if (got_vm) {
        if (try_patched_vermagic(buf, len, req_vm, &err1)) {
            ok = 1;
            goto out;
        }
        kmsg[0] = '\0';
        (void)drain_kmsg(kfd, kmsg, sizeof(kmsg));
    } else if (!got_vm && err1 == ENOEXEC) {
        struct utsname uts;
        if (uname(&uts) == 0) {
            static const char *const suffixes[] = {
                "SMP preempt mod_unload modversions aarch64",
                "SMP preempt mod_unload aarch64",
                "SMP preempt mod_unload modversions ARMv8 p2v8 ",
                "SMP preempt mod_unload ARMv8 p2v8 ",
                "SMP preempt_rt mod_unload modversions aarch64",
                "SMP mod_unload modversions aarch64",
                "SMP mod_unload aarch64"
            };
            for (size_t i = 0; i < sizeof(suffixes) / sizeof(suffixes[0]); i++) {
                snprintf(req_vm, sizeof(req_vm), "%s %s", uts.release, suffixes[i]);
                if (try_patched_vermagic(buf, len, req_vm, &err1)) {
                    ok = 1;
                    goto out;
                }
            }
        }
    }

out:
    if (kfd >= 0) close(kfd);
    if (toggled_devkmsg) write_small_file("/proc/sys/kernel/printk_devkmsg", saved_devkmsg);
    free(buf);
    if (ok) {
        puts("ok");
        return 0;
    }
    fprintf(stderr, "insmod %s failed (%d: %s)\n", path, err1, strerror(err1));
    if (kmsg[0]) fprintf(stderr, "%s", kmsg);
    return 1;
}

static void write_trace_body_redacted(FILE *fp, const char *body)
{
    const char *p = body;
    while (*p) {
        const char *eol = strchr(p, '\n');
        size_t len = eol ? (size_t)(eol - p) : strlen(p);
        const char *sp1 = memchr(p, ' ', len);
        int keep_tag = 0;
        if (sp1) {
            const char *ev = sp1 + 1;
            size_t rem = len - (size_t)(ev - p);
            if ((rem >= 5 && memcmp(ev, "init ", 5) == 0) ||
                (rem >= 6 && memcmp(ev, "calib ", 6) == 0))
                keep_tag = 1;
        }
        if (keep_tag) {
            fwrite(p, 1, len, fp);
            fputc('\n', fp);
        } else {
            const char *bp = NULL;
            for (size_t i = 0; i + 3 <= len; i++) {
                if (p[i] == ' ' && p[i + 1] == 'b' && p[i + 2] == '=') {
                    bp = p + i + 3;
                    break;
                }
            }
            if (bp) {
                const char *q = bp;
                while ((size_t)(q - p) < len && *q != ' ') q++;
                fwrite(p, 1, (size_t)(q - p), fp);
                if ((size_t)(q - p) < len && *q == ' ')
                    fputs(" [redacted]", fp);
                fputc('\n', fp);
            } else {
                fwrite(p, 1, len, fp);
                fputc('\n', fp);
            }
        }
        if (!eol) break;
        p = eol + 1;
    }
}

static int dump_kernel_trace(const char *key, FILE *fp, int clear_after, int redact_tags)
{
    uint32_t cursor = 0U;
    int got_any = 0;
    for (int page = 0; page < 80; page++) {
        char cmd[32], out[512];
        snprintf(cmd, sizeof(cmd), "trace %u", cursor);
        long rc = send_ctl(key, cmd, out, sizeof(out));
        if (rc != 0) {
            if (strstr(out, "debug disabled") != NULL) {
                fprintf(fp, "(release build - trace ring disabled)\n");
                return 0;
            }
            fprintf(fp, "(backend unreachable)\n");
            return 1;
        }
        if (strncmp(out, "eof", 3) == 0) {
            if (!got_any) fprintf(fp, "(empty - %s)\n", out);
            break;
        }
        if (strncmp(out, "next=", 5) != 0) break;
        char *nl = strchr(out, '\n');
        uint32_t next_seq = (uint32_t)strtoul(out + 5, NULL, 10);
        char *drop_p = strstr(out, "drop=");
        if (drop_p && (!nl || drop_p < nl)) {
            unsigned long dropped = strtoul(drop_p + 5, NULL, 10);
            fprintf(fp, "# dropped=%lu\n", dropped);
        }
        if (nl && nl[1]) {
            if (redact_tags) write_trace_body_redacted(fp, nl + 1);
            else fputs(nl + 1, fp);
            got_any = 1;
        }
        if (next_seq <= cursor) break;
        cursor = next_seq;
    }
    if (clear_after) {
        char out[64];
        (void)send_ctl(key, "trace_clear", out, sizeof(out));
    }
    return 0;
}

static int run_argv_first_line(const char *path, char *const argv[], char *out, size_t cap)
{
    if (!out || cap == 0) return -1;
    out[0] = '\0';
    if (access(path, X_OK) != 0) return -1;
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
        int dn = open("/dev/null", O_WRONLY);
        if (dn >= 0) {
            (void)dup2(dn, STDERR_FILENO);
            if (dn > STDERR_FILENO) close(dn);
        }
        close(pfd[1]);
        execv(path, argv);
        _exit(127);
    }
    close(pfd[1]);
    size_t used = 0;
    while (used + 1 < cap) {
        ssize_t n = read(pfd[0], out + used, cap - 1 - used);
        if (n <= 0) break;
        used += (size_t)n;
    }
    out[used] = '\0';
    char drain[128];
    while (read(pfd[0], drain, sizeof(drain)) > 0) {}
    close(pfd[0]);
    int st = 0;
    (void)waitpid(pid, &st, 0);
    for (size_t i = 0; out[i]; i++) {
        if (out[i] == '\r' || out[i] == '\n') { out[i] = '\0'; break; }
    }
    return (WIFEXITED(st) && WEXITSTATUS(st) == 0 && out[0]) ? 0 : -1;
}

static void getprop_val(const char *prop, char *out, size_t cap)
{
    char *argv[3] = { "getprop", (char *)prop, NULL };
    if (run_argv_first_line("/system/bin/getprop", argv, out, cap) != 0)
        snprintf(out, cap, "unknown");
}

static void write_file_tail(FILE *fp, const char *path, size_t max_bytes)
{
    int fd = open(path, O_RDONLY);
    if (fd < 0) {
        fprintf(fp, "(missing: %s)\n", path);
        return;
    }
    struct stat st;
    if (fstat(fd, &st) == 0 && st.st_size > 0) {
        if ((size_t)st.st_size > max_bytes) {
            (void)lseek(fd, st.st_size - (off_t)max_bytes, SEEK_SET);
            fprintf(fp, "... (truncated to last %zu bytes)\n", max_bytes);
        }
    }
    char buf[1024];
    size_t total = 0;
    int last_ch = '\n';
    while (total < max_bytes) {
        size_t want = sizeof(buf);
        if (want > max_bytes - total) want = max_bytes - total;
        ssize_t n = read(fd, buf, want);
        if (n <= 0) break;
        fwrite(buf, 1, (size_t)n, fp);
        last_ch = (unsigned char)buf[n - 1];
        total += (size_t)n;
    }
    close(fd);
    if (total == 0) fprintf(fp, "(empty)\n");
    else if (last_ch != '\n') fputc('\n', fp);
}

static void write_policy_summary(FILE *fp)
{
    FILE *pf = fopen(KHUSH_POLICY_FILE, "r");
    if (!pf) {
        fprintf(fp, "(no policy.conf)\n");
        return;
    }
    int n_watch = 0, n_iso = 0, n_light = 0, n_std = 0, n_strict = 0, n_custom = 0;
    int n_hide = 0, n_allow = 0, n_path = 0;
    char line[MAX_LINE];
    while (fgets(line, sizeof(line), pf)) {
        char *s = line;
        while (*s == ' ' || *s == '\t') s++;
        if (*s == '#' || *s == '\0' || *s == '\n') continue;
        size_t len = strlen(s);
        while (len > 0 && (s[len - 1] == '\n' || s[len - 1] == '\r')) s[--len] = '\0';
        if (strncmp(s, "watch=", 6) == 0) {
            n_watch++;
            const char *colon = strchr(s + 6, ':');
            uint32_t wf = KHUSH_FLAG_DEFAULT;
            if (colon) (void)parse_watch_spec(colon + 1, &wf);
            if (wf & KHUSH_FLAG_ALLOWLIST) n_iso++;
            uint32_t lay = wf & KHUSH_FLAG_LAYERS_MASK;
            if (lay == KHUSH_PROFILE_IPC_ONLY) n_light++;
            else if (lay == KHUSH_PROFILE_STANDARD) n_std++;
            else if (lay == KHUSH_PROFILE_STRICT) n_strict++;
            else n_custom++;
        } else if (strncmp(s, "hide=", 5) == 0) {
            n_hide++;
        } else if (strncmp(s, "allow=", 6) == 0) {
            n_allow++;
        } else if (strncmp(s, "hidepath=", 9) == 0) {
            n_path++;
        }
    }
    fclose(pf);
    fprintf(fp, "watched=%d (isolation=%d, light=%d, standard=%d, strict=%d, custom=%d)\n"
                "hidden=%d allow=%d hidepaths=%d\n",
            n_watch, n_iso, n_light, n_std, n_strict, n_custom, n_hide, n_allow, n_path);
}

static void write_installed_modules(FILE *fp)
{
    DIR *d = opendir("/data/adb/modules");
    if (!d) {
        fprintf(fp, "(unavailable)\n");
        return;
    }
    int count = 0;
    struct dirent *de;
    while ((de = readdir(d)) != NULL) {
        if (de->d_name[0] == '.') continue;
        char prop_path[384], dis_path[384];
        snprintf(prop_path, sizeof(prop_path), "/data/adb/modules/%.127s/module.prop", de->d_name);
        snprintf(dis_path, sizeof(dis_path), "/data/adb/modules/%.127s/disable", de->d_name);
        FILE *pf = fopen(prop_path, "r");
        if (!pf) continue;
        char id[96] = "", ver[64] = "", line[256];
        while (fgets(line, sizeof(line), pf)) {
            size_t l = strlen(line);
            while (l > 0 && (line[l - 1] == '\n' || line[l - 1] == '\r')) line[--l] = '\0';
            if (strncmp(line, "id=", 3) == 0) snprintf(id, sizeof(id), "%.95s", line + 3);
            else if (strncmp(line, "version=", 8) == 0) snprintf(ver, sizeof(ver), "%.63s", line + 8);
        }
        fclose(pf);
        int disabled = (access(dis_path, F_OK) == 0);
        fprintf(fp, "- %s (%s)%s\n", id[0] ? id : de->d_name, ver[0] ? ver : "?",
                disabled ? " [disabled]" : "");
        count++;
    }
    closedir(d);
    if (count == 0) fprintf(fp, "(none)\n");
}

static void write_pstore_logs(FILE *fp)
{
    DIR *d = opendir("/sys/fs/pstore");
    if (!d) {
        fprintf(fp, "(unavailable)\n");
        return;
    }
    int found = 0;
    struct dirent *de;
    while ((de = readdir(d)) != NULL && found < 4) {
        if (de->d_name[0] == '.') continue;
        if (strncmp(de->d_name, "dmesg-", 6) != 0 && strncmp(de->d_name, "console-", 8) != 0)
            continue;
        char full[384];
        snprintf(full, sizeof(full), "/sys/fs/pstore/%.127s", de->d_name);
        fprintf(fp, "--- %s ---\n", de->d_name);
        write_file_tail(fp, full, 6144U);
        found++;
    }
    closedir(d);
    if (found == 0) fprintf(fp, "(none)\n");
}

static void write_filtered_kmsg(FILE *fp)
{
    int fd = open("/dev/kmsg", O_RDONLY | O_NONBLOCK);
    if (fd < 0) {
        fprintf(fp, "(unavailable)\n");
        return;
    }
    int matched = 0, reads = 0;
    char buf[1024];
    while (matched < 40 && reads < 4000) {
        ssize_t n = read(fd, buf, sizeof(buf) - 1);
        if (n <= 0) {
            if (n < 0 && errno == EPIPE) continue;
            break;
        }
        reads++;
        buf[n] = '\0';
        const char *msg = strchr(buf, ';');
        msg = msg ? (msg + 1) : buf;
        if (strstr(msg, "khush") || strstr(msg, "KHush") || strstr(msg, "kprobe") ||
            strstr(msg, "Oops") || strstr(msg, "BUG:") || strstr(msg, "CFI") ||
            strstr(msg, "vermagic") || strstr(msg, "Kernel panic")) {
            fputs(msg, fp);
            if (buf[n - 1] != '\n') fputc('\n', fp);
            matched++;
        }
    }
    close(fd);
    if (matched == 0) fprintf(fp, "(no matching kernel messages)\n");
}

static void detect_binder_impl(char *out, size_t cap)
{
    static const char *const paths[] = {
        "/sys/module/binder/parameters/active_impl",
        "/sys/module/binder/parameters/impl",
        "/sys/module/rust_binder/parameters/impl"
    };
    char tmp[64];
    for (size_t i = 0; i < sizeof(paths) / sizeof(paths[0]); i++) {
        if (read_small_file(paths[i], tmp, sizeof(tmp)) > 0) {
            tmp[strcspn(tmp, "\r\n")] = '\0';
            if (tmp[0]) {
                snprintf(out, cap, "%s", tmp);
                return;
            }
        }
    }
    FILE *mf = fopen("/proc/modules", "r");
    if (mf) {
        char line[256];
        int has_rust = 0;
        while (fgets(line, sizeof(line), mf)) {
            if (strncmp(line, "rust_binder ", 12) == 0) { has_rust = 1; break; }
        }
        fclose(mf);
        if (has_rust) {
            snprintf(out, cap, "rust_binder(module)");
            return;
        }
    }
    snprintf(out, cap, "c(default)");
}

static int count_packages_list(void)
{
    FILE *fp = fopen(KHUSH_PACKAGES_LIST, "r");
    if (!fp) return -1;
    int cnt = 0;
    char line[2048];
    while (fgets(line, sizeof(line), fp)) {
        drain_line_tail(fp, line);
        if (line[0] && line[0] != '\n') cnt++;
    }
    fclose(fp);
    return cnt;
}

static FILE *open_bugreport_exclusive(const char *path)
{
    int fd = open(path, O_WRONLY | O_CREAT | O_EXCL | O_NOFOLLOW | O_CLOEXEC, 0600);
    if (fd < 0) return NULL;
    FILE *fp = fdopen(fd, "w");
    if (!fp) {
        close(fd);
        (void)unlink(path);
        return NULL;
    }
    return fp;
}

static int cmd_bugreport(const char *key, const char *out_arg)
{
    FILE *fp = NULL;
    char saved_path[256] = "";
    int to_stdout = (out_arg && strcmp(out_arg, "-") == 0);

    if (to_stdout) {
        fp = stdout;
    } else if (out_arg && out_arg[0]) {
        snprintf(saved_path, sizeof(saved_path), "%.255s", out_arg);
        fp = open_bugreport_exclusive(saved_path);
    } else {
        time_t now = time(NULL);
        struct tm tmv;
        char stamp[32];
        if (!gmtime_r(&now, &tmv) ||
            strftime(stamp, sizeof(stamp), "%Y%m%d-%H%M%S", &tmv) == 0)
            snprintf(stamp, sizeof(stamp), "report");

        static const char *const dirs[] = {
            "/sdcard/Download", "/storage/emulated/0/Download", KHUSH_DATA_DIR
        };
        for (size_t i = 0; i < sizeof(dirs) / sizeof(dirs[0]) && !fp; i++) {
            (void)mkdir(dirs[i], strcmp(dirs[i], KHUSH_DATA_DIR) == 0 ? 0700 : 0755);
            snprintf(saved_path, sizeof(saved_path), "%s/khush-bugreport-%s.txt", dirs[i], stamp);
            fp = open_bugreport_exclusive(saved_path);
            if (!fp && errno == EEXIST) {
                snprintf(saved_path, sizeof(saved_path), "%s/khush-bugreport-%s-%d.txt",
                         dirs[i], stamp, (int)getpid());
                fp = open_bugreport_exclusive(saved_path);
            }
        }
    }
    if (!fp) {
        fprintf(stderr, "bugreport open failed: %s\n", strerror(errno));
        return 1;
    }

    struct utsname uts;
    char mfg[64], model[64], rel[32], sdk[16], disp[128], se[16] = "unknown";
    getprop_val("ro.product.manufacturer", mfg, sizeof(mfg));
    getprop_val("ro.product.model", model, sizeof(model));
    getprop_val("ro.build.version.release", rel, sizeof(rel));
    getprop_val("ro.build.version.sdk", sdk, sizeof(sdk));
    getprop_val("ro.build.display.id", disp, sizeof(disp));
    if (read_small_file("/sys/fs/selinux/enforce", se, sizeof(se)) > 0) {
        se[0] = (se[0] == '1') ? '1' : '0';
        se[1] = '\0';
    }

    char mgr_ver[128] = "";
    char *ksu_av[3] = { "ksud", "-V", NULL };
    char *ap_av[3]  = { "apd", "-V", NULL };
    char *mag_av[3] = { "magisk", "-v", NULL };
    if (run_argv_first_line("/data/adb/ksu/bin/ksud", ksu_av, mgr_ver, sizeof(mgr_ver)) != 0 &&
        run_argv_first_line("/data/adb/ksud", ksu_av, mgr_ver, sizeof(mgr_ver)) != 0 &&
        run_argv_first_line("/data/adb/ap/bin/apd", ap_av, mgr_ver, sizeof(mgr_ver)) != 0 &&
        run_argv_first_line("/data/adb/apd", ap_av, mgr_ver, sizeof(mgr_ver)) != 0 &&
        run_argv_first_line("/system/bin/magisk", mag_av, mgr_ver, sizeof(mgr_ver)) != 0 &&
        run_argv_first_line("/sbin/magisk", mag_av, mgr_ver, sizeof(mgr_ver)) != 0) {
        if (access("/data/adb/ksu", F_OK) == 0) snprintf(mgr_ver, sizeof(mgr_ver), "KernelSU");
        else if (access("/data/adb/ap", F_OK) == 0) snprintf(mgr_ver, sizeof(mgr_ver), "APatch");
        else if (access("/data/adb/magisk", F_OK) == 0) snprintf(mgr_ver, sizeof(mgr_ver), "Magisk");
        else snprintf(mgr_ver, sizeof(mgr_ver), "unknown");
    }

    char binder_impl[64];
    detect_binder_impl(binder_impl, sizeof(binder_impl));
    long page_sz = sysconf(_SC_PAGESIZE);
    long taddr = prctl(PR_GET_TAGGED_ADDR_CTRL, 0, 0, 0, 0);
    int pkg_cnt = count_packages_list();

    fprintf(fp, "=== KHush Diagnostic Report ===\n");
    fprintf(fp, "device: %s %s\n", mfg, model);
    fprintf(fp, "android: %s (SDK %s)\n", rel, sdk);
    fprintf(fp, "build: %s\n", disp);
    if (uname(&uts) == 0)
        fprintf(fp, "kernel: %s (%s)\n", uts.release, uts.machine);
    fprintf(fp, "page_size: %ld\n", page_sz);
    fprintf(fp, "binder_impl: %s\n", binder_impl);
    if (taddr >= 0) fprintf(fp, "tagged_addr: 0x%lx\n", (unsigned long)taddr);
    else fprintf(fp, "tagged_addr: unsupported\n");
    fprintf(fp, "packages_count: %d\n", pkg_cnt);
    fprintf(fp, "selinux_enforcing: %s\n", se);
    fprintf(fp, "root_manager: %s\n", mgr_ver);

    fprintf(fp, "\n=== Module ===\n");
    write_file_tail(fp, "/data/adb/modules/khush/module.prop", 1024U);

    fprintf(fp, "\n=== Kernel Status ===\n");
    char st_out[512];
    if (send_ctl(key, "status", st_out, sizeof(st_out)) == 0)
        fprintf(fp, "%s\n", st_out);
    else
        fprintf(fp, "offline\n");

    fprintf(fp, "\n=== Policy Summary (package names redacted) ===\n");
    write_policy_summary(fp);

    fprintf(fp, "\n=== Boot Log ===\n");
    write_file_tail(fp, KHUSH_DATA_DIR "/boot.log", 8192U);

    fprintf(fp, "\n=== Installed Modules ===\n");
    write_installed_modules(fp);

    fprintf(fp, "\n=== Kernel Trace (tags redacted) ===\n");
    (void)dump_kernel_trace(key, fp, 0, 1);

    fprintf(fp, "\n=== Filtered Kernel Messages ===\n");
    write_filtered_kmsg(fp);

    fprintf(fp, "\n=== Pstore Crash Logs ===\n");
    write_pstore_logs(fp);

    if (!to_stdout) {
        fclose(fp);
        if (strncmp(saved_path, KHUSH_DATA_DIR "/", sizeof(KHUSH_DATA_DIR)) == 0)
            (void)chmod(saved_path, 0600);
        else
            (void)chmod(saved_path, 0640);
        puts(saved_path);
    }
    return 0;
}

static void usage(FILE *fp)
{
    fprintf(fp,
        "usage: khush-ctl <command> [args]\n"
        "\n"
        "Module & runtime:\n"
        "  status                        Show kernel backend status and counters\n"
        "  enable | disable              Toggle filtering globally\n"
        "  reload                        Sync policy.conf into the kernel\n"
        "  calibrate                     Run kernel VFS and task calibration\n"
        "  insmod <file.ko>              Load LKM (auto-binds symbols and vermagic)\n"
        "  load <file.kpm> | unload      Load or unload KPM via KernelPatch\n"
        "  apply-codes <file|->          Load AIDL transaction codes\n"
        "  resolve-codes [dex]           Resolve and load AIDL codes in Android mntns\n"
        "  watch-daemon                  Watch policy.conf and packages.list\n"
        "  trace [--clear]               Dump kernel debug trace ring (debug build)\n"
        "  bugreport [path|-]            Save diagnostic report for GitHub issues\n"
        "\n"
        "Policy rules:\n"
        "  watch-add <pkg> [spec]        Add watched app (default: standard)\n"
        "  watch-mode <pkg> <spec>       Change visibility mode or profile\n"
        "  watch-del <pkg>               Remove watched app\n"
        "  hide-add <pkg>                Hide package from watched apps\n"
        "  hide-del <pkg>                Remove package from hidden list\n"
        "  allow-add <pkg>               Keep package visible in Isolation mode\n"
        "  allow-del <pkg>               Remove package from allowed list\n"
        "  hidepath-add </abs/path>      Hide file or directory path\n"
        "  hidepath-del </abs/path>      Remove hidden path\n"
        "  dump-policy                   Print policy.conf\n"
        "  list-packages                 List installed packages as JSON\n"
        "  raw <cmd>                     Send raw control command to backend\n"
        "\n"
        "spec: light (ipc) | standard | strict | allow[,light|standard|strict] | 0xHEX\n");
}

int main(int argc, char **argv)
{
    if (argc < 2) { usage(stderr); return 1; }
    if (strcmp(argv[1], "-h") == 0 || strcmp(argv[1], "--help") == 0 || strcmp(argv[1], "help") == 0) {
        usage(stdout);
        return 0;
    }

    char key_buf[64];
    const char *key = resolve_superkey(key_buf, sizeof(key_buf));
    const char *cmd = argv[1];
    char out[512];

    if (strcmp(cmd, "status") == 0) {
        long rc = send_ctl(key, "status", out, sizeof(out));
        if (rc != 0) { fprintf(stderr, "status failed (%ld)\n", rc); return 1; }
        puts(out);
        return 0;
    }
    if (strcmp(cmd, "calibrate") == 0) {
        int rc = calibrate_kernel_all(key, 1);
        puts(rc == 0 ? "ok" : "err");
        return rc == 0 ? 0 : 1;
    }
    if (strcmp(cmd, "insmod") == 0 && argc >= 3) return cmd_insmod(argv[2]);
    if (strcmp(cmd, "load") == 0 && argc >= 3) {
        long rc = syscall(KHUSH_NR_SUPERCALL, key, kp_ver_cmd(key, SUPERCALL_KPM_LOAD),
                          argv[2], "", NULL);
        if (rc != 0) { fprintf(stderr, "load failed (%ld)\n", rc); return 1; }
        puts("ok");
        return 0;
    }
    if (strcmp(cmd, "unload") == 0) {
        long rc = syscall(KHUSH_NR_SUPERCALL, key, kp_ver_cmd(key, SUPERCALL_KPM_UNLOAD),
                          KHUSH_MOD_NAME, NULL);
        if (rc != 0) { fprintf(stderr, "unload failed (%ld)\n", rc); return 1; }
        puts("ok");
        return 0;
    }
    if (strcmp(cmd, "enable") == 0 || strcmp(cmd, "disable") == 0) {
        const char *arg = (cmd[0] == 'e') ? "enable 1" : "enable 0";
        long rc = send_ctl(key, arg, out, sizeof(out));
        if (rc == 0) wait_probe_sync(key);
        puts(rc == 0 ? out : "err");
        return rc == 0 ? 0 : 1;
    }
    if (strcmp(cmd, "apply-codes") == 0 && argc >= 3) return apply_codes(key, argv[2]);
    if (strcmp(cmd, "resolve-codes") == 0) return cmd_resolve_codes(key, argc >= 3 ? argv[2] : NULL);
    if (strcmp(cmd, "reload") == 0) return reload_policy(key);
    if (strcmp(cmd, "watch-daemon") == 0) return run_watch_daemon(key);
    if (strcmp(cmd, "watch-mode") == 0 && argc >= 4) {
        return policy_edit_and_reload(key, "watch=", argv[2], argv[3], 1, 0);
    }
    if (strcmp(cmd, "watch-add") == 0 && argc >= 3) {
        return policy_edit_and_reload(key, "watch=", argv[2], argc >= 4 ? argv[3] : NULL, 1, 0);
    }

    static const struct {
        const char *cmd;
        const char *prefix;
        int         add;
        int         is_path;
    } edit_cmds[] = {
        { "watch-del",    "watch=",    0, 0 },
        { "hide-add",     "hide=",     1, 0 },
        { "hide-del",     "hide=",     0, 0 },
        { "allow-add",    "allow=",    1, 0 },
        { "allow-del",    "allow=",    0, 0 },
        { "hidepath-add", "hidepath=", 1, 1 },
        { "hidepath-del", "hidepath=", 0, 1 },
    };
    if (argc >= 3) {
        for (size_t i = 0; i < sizeof(edit_cmds) / sizeof(edit_cmds[0]); i++) {
            if (strcmp(cmd, edit_cmds[i].cmd) == 0) {
                return policy_edit_and_reload(key, edit_cmds[i].prefix, argv[2], NULL,
                                              edit_cmds[i].add, edit_cmds[i].is_path);
            }
        }
    }

    if (strcmp(cmd, "dump-policy") == 0) return dump_policy();
    if (strcmp(cmd, "list-packages") == 0) return list_packages_json();
    if (strcmp(cmd, "trace") == 0) {
        int clr = (argc >= 3 && strcmp(argv[2], "--clear") == 0);
        return dump_kernel_trace(key, stdout, clr, 0);
    }
    if (strcmp(cmd, "bugreport") == 0) {
        return cmd_bugreport(key, argc >= 3 ? argv[2] : NULL);
    }
    if (strcmp(cmd, "raw") == 0 && argc >= 3) {
        long rc = send_ctl(key, argv[2], out, sizeof(out));
        puts(out);
        return rc == 0 ? 0 : 1;
    }

    usage(stderr);
    return 1;
}
