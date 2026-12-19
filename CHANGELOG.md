# Changelog

## v0.2-beta.1

Performance overhaul and early bug fixes from `v0.1` testing.

- Switch LKM control channel from `prctl` to `reboot` so idle trap overhead drops to zero
- Replace per-component `inode_permission` and LTO-fragile `complete_walk` LKM probes with once-per-call `filename_lookup`, `vfs_getattr_nosec`, and `do_filp_open` hooks (fixes `vfs=2` on newer `android16-6.12` builds and eliminates cold-page lookup misses)
- Replace `iterate_dir` + per-entry `filldir64` LKM probes with a single `getdents64` filter
- Validate `inode->i_generation` (`FS_IOC_GETVERSION`) to prevent false positives on recycled inodes
- Auto-reload mismatched release/debug LKM variants on soft reboot in `service.sh`
- Chunk WebUI package metadata loading, defer system app metadata until shown, and keep scrolling passive

## v0.1

First release of KHush.

- Kernel-level app and folder hiding across Binder IPC and VFS (no Zygote or app injection)
- Per-app Selective (denylist) and Isolation (allowlist) modes (`Light`, `Standard`, `Strict`)
- Dynamic hook disarming on GKI `5.10-6.18` when paused or empty
- Prebuilt GKI modules (`5.10-6.18`), APatch KPM (`3.18-6.18`), and in-tree kernel patch (`4.14-6.18`)
- Compatible with KernelSU, APatch, Magisk, and temporary/late-load root (DFRoot, GhostLock)
