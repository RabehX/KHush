# Changelog

## v0.1

First release of KHush.

- Kernel-level app and folder hiding across Binder IPC and VFS (no Zygote or app injection)
- Per-app Selective (denylist) and Isolation (allowlist) modes (`Light`, `Standard`, `Strict`)
- Dynamic hook disarming on GKI `5.10-6.18` when paused or empty
- Prebuilt GKI modules (`5.10-6.18`), APatch KPM (`3.18-6.18`), and in-tree kernel patch (`4.14-6.18`)
- Compatible with KernelSU, APatch, Magisk, and temporary/late-load root (DFRoot, GhostLock)
