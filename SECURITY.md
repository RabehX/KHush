# Security Policy

## Supported Versions

Only the latest release is supported.

| Version | Supported |
| :--- | :--- |
| `v0.1` | Yes |

## Reporting a Vulnerability

Do not open public issues for kernel crashes, memory safety bugs, or privilege escalation issues.

Report them privately via [GitHub Security Advisories](https://github.com/RabehX/KHush/security/advisories/new) with:

- Diagnostic report (`Settings -> System status -> Save bug report` or `khush-ctl bugreport`, which includes `status`, `boot.log`, and `/sys/fs/pstore` crash logs)
- Reproduction steps

## Scope

In scope:
- Kernel panics, invalid pointer dereferences, out-of-bounds access, or deadlocks in `core/`, `lkm/`, `kpm/`, or `patches/`.
- Privilege boundary issues (non-root access to `prctl(0x4B485331)` or `/data/adb/khush/`).
- Binder parcel corruption or unintended cross-app data exposure.
- Command injection or privilege escalation in `cli/`, `module/*.sh`, or `webui/`.

Out of scope:
- Detection updates from third-party apps using heuristics outside KHush's current filters (open a normal issue instead).
- Crashes from loading a mismatched KMI `.ko` on a custom non-GKI kernel.
- Bugs in root managers, KernelPatch, or OEM kernels.
