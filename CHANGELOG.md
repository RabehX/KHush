# Changelog

## v0.2-beta.4

Security, concurrency, stability, and Binder/VFS coverage hardening across Android 11 to 17 and GKI `5.10` to `6.18`.

- Fix policy bank concurrency races with `SEQ_CST` bank handoff, bounded lock-release wait for active readers, atomic double-buffered transaction code reloads (`codes_begin` / `codes_commit`), and session cleanup on `clear`
- Fix self-hiding across all Binder and VFS lookup layers so a watched app that is also listed as hidden never hides itself
- Fix Android 14 to 17 `ParceledListSlice` handling with strict `excise_budget` + in-place sanitization fallback (replacing `dead_target`), null-`applicationInfo` `PackageInfo` support (APEX/archived packages), and 32-bit compat offset relocation
- Fix `getPackagesHoldingPermissions` flag stripping, split `IAppOpsService` (`checkPackage` vs `checkOperation`/`noteOperation`/`checkOperationRaw`), support Android 14–16 `canPackageQuery(String, String[])`, and add `getLaunchIntentSenderForPackage`, `getIntentSenderWithFeature`/`getIntentSender` (windowed 1024B scan), `getAppOpPermissionPackages`, `requestPackageChecksums`, `getDeclaredSharedLibraries`, `getSharedLibraries`, and additional PMS/Launcher/IMM/Shortcut methods
- Fix Rust Binder multi-transaction batching with per-patch user restoration, nested synchronous Binder reply stack (LIFO depth 4), LRU stale pool reclamation, and Rust-only Binder `ioctl` resolution
- Harden ARM64 read-only user writes (two-phase verify-then-commit across page boundaries, `physvirt_offset` linear-map math, `preempt_disable`, 52-bit VA & `KASAN_HW_TAGS` pointer validation) and keep all `core/` stack frames under 512 bytes
- Add `filename_parentat` LKM VFS coverage, socket-only `writev` filtering across LKM/KPM/in-tree, `filldir64`/`compat_filldir` in-tree hooks, dynamic KPM MTE uaccess fallback, and prevent live KPM unload UAF in `uninstall.sh`
- Harden `khush-ctl`, `service.sh`, and WebUI: stage `.khush_resolver.dex` in `0700` `/data/adb/khush/` (`O_EXCL|O_NOFOLLOW`, `0400`), protect `policy.conf` (`0600`), auto-allow Trichrome/WebView in Isolation mode, fix `watch-daemon` (`IN_CLOSE_WRITE|IN_CREATE|IN_IGNORED`), redact trace tags in `bugreport`, serialize WebUI syncs, and add `--recalibrate`

## v0.2-beta.3

Fix `codes=0` (`libnativeloader.so` not found) under `ksud 4.x` isolated mount namespaces.

- Add native `khush-ctl resolve-codes` command that enters the live Android mount namespace (`zygote64` / `system_server` / PID 1 via `setns(CLONE_NEWNS)`), clones a clean Android `BOOTCLASSPATH` environment without inherited `LD_*` overrides, stages a read-only `.dex` fallback if needed, and retries across `app_process64`, explicit APEX `LD_LIBRARY_PATH`, and `dalvikvm64`
- Switch `service.sh` (boot and `--resolve-codes` recovery) to call `khush-ctl resolve-codes` and log concise namespace/APEX diagnostics on failure

## v0.2-beta.2

Real-device fixes across Android 13 to 17 and GKI `5.10` to `6.18`, plus WebUI scroll smoothing.

- Fix ARM64 Scudo TBI (`0xb4...`) and MTE tagged user pointers failing `copy_from_user_nofault` / `copy_to_user_nofault` / `AT S1E0R` on Linux `6.1` to `6.18` (fixes `tx_seen=0` and unfiltered `getdents64` on Android 14 to 17 devices)
- Fix `BaseParceledListSlice` retriever excision on Android 14 to 17 (`writeNoException` header at offset 0 and final batch without trailing zero marker)
- Fix `Intent` parcel parsing for Android 14 to 17 flat `OpaqueUri` and `HierarchicalUri` layouts, probed automatically by `AidlCodeResolver`
- Add Rust Binder (`rust_binder_fops`) ioctl request patching, user-buffer restoration, and reply filtering for `android16-6.12` and `android17-6.18`
- Fix `codes=0` under `ksud 4.x` and Android 14+ read-only DCL: set `khush-resolver.dex` to `0444`, recover `BOOTCLASSPATH` / `ANDROID_*` in `service.sh`, add `dalvikvm64` fallback and retry, and log resolver errors
- Fix `khush-ctl` high-bit `i_generation` handling, long `packages.list` lines, and `getPackagesHoldingPermissions` flag stripping; add page size, binder implementation, tagged-address ABI, and package count to `bugreport`
- Smooth WebUI scrolling and tab switches: quantize virtual pool updates per row, debounce uncached app icon loads, drop forced GPU layer allocation on list rows, keep the apps view mounted across tabs, and report `codes=0` in Settings diagnostics with one-tap recovery via Recalibrate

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
