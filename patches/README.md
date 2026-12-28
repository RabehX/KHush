# In-Tree Kernel Integration (`CONFIG_KHUSH=y`)

Build KHush directly into an `arm64` Android or GKI kernel (`Linux 4.14-6.18`) alongside KernelSU or SUSFS. Uses direct function calls with no `kprobe` overhead and no runtime offset calibration.

## 1. Copy Sources

From the KHush repo root:

```bash
cp patches/include/linux/khush.h <kernel>/include/linux/khush.h
mkdir -p <kernel>/drivers/khush
cp -r core patches/Kconfig patches/Makefile patches/khush_intree.c <kernel>/drivers/khush/
```

## 2. Apply Hooks

[gki-hooks.patch](gki-hooks.patch) targets `android16-6.12` GKI (including `drivers/Kconfig` and `drivers/Makefile`):

```bash
git -C <kernel> apply /path/to/khush/patches/gki-hooks.patch
```

Enable `CONFIG_KHUSH=y` in your defconfig (for example `arch/arm64/configs/gki_defconfig`).

### Hook Points (for porting to `4.14-6.6`)

| File | Function | Hook |
| :--- | :--- | :--- |
| `fs/namei.c` | `inode_permission()` | Return `-ENOENT` if `khush_vfs_should_hide_inode(inode)` is true |
| `fs/namei.c` | `complete_walk()` | Return `-ENOENT` if `khush_vfs_should_hide_path(&nd->path)` is true (before the `!(nd->state & ND_JUMPED)` check) |
| `fs/readdir.c` | `iterate_dir()` | Wrap `iterate_shared()` (or `iterate()` on `< 6.5`) with `khush_vfs_enter_dir(file)` / `khush_vfs_exit_dir()` |
| `fs/readdir.c` | `filldir64()` | If `khush_vfs_should_hide_dirent(ino, name, namlen)` is true, return `true` (`>= 6.1`) or `0` (`< 6.1`) |
| `drivers/android/binder_alloc.c` | `binder_alloc_copy_user_to_buffer()` | Save `buffer_offset` and `bytes` on entry; call `khush_binder_after_copy(alloc, buffer, orig_off, orig_bytes)` before `return 0;` |
| `drivers/android/binder.c` | `binder_transaction()` | Call `khush_binder_on_tx(tr, reply)` on entry and `khush_binder_on_tx_done()` on both normal and error exits |
| `drivers/android/binder.c` | `binder_ioctl()` | Declare `unsigned long khush_ctx[8] = { 0 };`; call `khush_hook_binder_ioctl_enter(...)` before `switch (cmd)` and `khush_hook_binder_ioctl_exit(...)` at `err_unlocked:` |
| `kernel/sys.c` | `getpriority` / `setpriority` | Return `-ESRCH` if `khush_prio_should_hide(which, who)` is true |
| `block/ioprio.c` | `ioprio_get` / `ioprio_set` | Return `-ESRCH` if `khush_ioprio_should_hide(which, who)` is true |
| `kernel/sys.c` | `prctl` | When `option == 0x4B485331`, return `khush_handle_prctl(arg2, arg3, arg4)` (`uid == 0` enforced) |
| `fs/read_write.c` | `do_writev()` | Call `khush_writev_should_suppress(fd, vec, vlen)` and return early if `> 0` |

## 3. Verify

Flash the KHush module zip on the built kernel. `service.sh` detects `backend=in-tree`, skips `.ko`/`.kpm` loading, resolves AIDL codes, loads `/data/adb/khush/policy.conf`, and starts `watch-daemon`:

```sh
/data/adb/modules/khush/bin/khush-ctl status
# ver=0.1 backend=in-tree enabled=1 ... calib=1 tcalib=1
```
