<p align="center">
  <img src="assets/logo.svg" width="84" height="84" alt="KHush" />
</p>

<h1 align="center">KHush</h1>

<p align="center"><em>Shhh... nothing to see here.</em></p>

<p align="center">
  <a href="https://github.com/RabehX/KHush/releases"><img src="https://img.shields.io/badge/version-v0.1-1f6feb?style=flat-square" alt="v0.1" /></a>
  <img src="https://img.shields.io/badge/arch-arm64-2ea043?style=flat-square" alt="arm64" />
  <img src="https://img.shields.io/badge/Android-12--17-3ddc84?style=flat-square" alt="Android 12-17" />
  <a href="LICENSE"><img src="https://img.shields.io/badge/license-GPL--3.0%20%2F%20GPL--2.0-6e7681?style=flat-square" alt="License" /></a>
</p>

Kernel-level app and folder hider for rooted `arm64` Android devices. Installs with an empty policy; nothing is hidden by default.

## Features

- Filters Binder IPC and VFS directly in the kernel, with no Zygote or app injection.
- Per-app **Selective** (denylist) and **Isolation** (allowlist) modes with `Light`, `Standard`, and `Strict` levels.
- Hide selected apps and custom storage folders (`/sdcard/...`).
- Filter hooks stay disarmed when paused or when no rules are active (GKI `5.10-6.18`).
- Supports GKI LKM, APatch KPM, in-tree kernel builds, and temporary/late-load root without a soft reboot.

## Requirements

- `arm64` device running Android 12 to 17
- Root manager: KernelSU, KernelSU Next, SukiSU, ReSukiSU (BakaSU), KowSU, APatch, or Magisk
- Temporary / late-load root: supported on runtime KernelSU loaders (such as DFRoot, GhostLock / Temporary-Root, and `ksud` late-load) on GKI kernels, with no boot-image patch or soft reboot required
- Kernel backend:
  - **GKI LKM**: Linux `5.10-6.18` (prebuilt per KMI)
  - **KernelPatch KPM**: Linux `3.18-6.18` (APatch / KernelPatch / SukiSU)
  - **In-tree patch**: Linux `4.14-6.18` (`CONFIG_KHUSH=y`, see [patches/README.md](patches/README.md))

## Installation & Usage

1. Download `KHush-v0.1-release.zip` from [Releases](https://github.com/RabehX/KHush/releases).
2. Flash the zip in your root manager and reboot (on temporary/late-load root, re-activating the loader runs `service.sh` without a full reboot).
3. Open the **KHush** WebUI from your manager (Magisk users can use [KsuWebUI](https://github.com/5ec1cff/KsuWebUIStandalone) or the CLI):
   - **Scope**: enable the apps you want to restrict. Tap an enabled app to choose its mode and protection level.
   - **Hidden**: pick apps to hide, or switch to **Allowed** for exceptions in Isolation mode.
   - **Folders**: pick folders on `/sdcard` to hide.
   - **Settings**: enable/pause KHush, change language, check status, or back up rules.
4. Force-stop and reopen each scoped app once so it clears cached app lists.

## Modes & Levels

| Mode | Behavior |
| :--- | :--- |
| **Selective** *(default)* | Hides only apps in **Hidden** and folders in **Folders**. |
| **Isolation** | Hides all other user apps automatically. System apps, active WebView, the app itself, and **Allowed** apps stay visible. |

| Level | What it filters |
| :--- | :--- |
| **Light** | App-list queries only (filesystem hooks stay off). |
| **Standard** *(default)* | App queries, app storage paths, and directory listings. |
| **Strict** | Standard plus removed/disabled app checks, UID checks, and log cleanup. |

## Configuration & CLI

Rules are saved in `/data/adb/khush/policy.conf` and kept across updates:

```ini
watch=com.example.target
watch=com.example.isolated:allow,strict
watch=com.example.light:light
hide=com.example.hidden
allow=com.example.companion
hidepath=/sdcard/PrivateFolder
```

CLI: `/data/adb/modules/khush/bin/khush-ctl`

```sh
khush-ctl status
khush-ctl reload
khush-ctl enable | disable
khush-ctl watch-add <pkg> [allow,strict]
khush-ctl watch-mode <pkg> <spec>    # light, standard, strict, allow,strict
khush-ctl hide-add <pkg>
khush-ctl allow-add <pkg>
khush-ctl hidepath-add </abs/path>
khush-ctl bugreport
khush-ctl trace                      # debug build only
```

## Troubleshooting

- **WebUI shows Offline**: tap **Settings -> System status -> Save bug report** (or run `khush-ctl bugreport`) and check `/data/adb/khush/boot.log`. Custom non-GKI kernels without matching KMI symbols need APatch KPM or the [in-tree patch](patches/README.md).
- **Scoped app still sees a hidden app**: force-stop the scoped app once after editing rules, or switch that app to **Strict** or **Isolation**.
- **Reporting a bug**: flash `KHush-v0.1-debug.zip`, reproduce the issue once, tap **Settings -> System status -> Save bug report** to save `khush-bugreport-*.txt` to `Downloads`, attach it to an issue, then switch back to `KHush-v0.1-release.zip`.
- **Reset rules**: use **Settings -> Reset all** in WebUI, or delete `/data/adb/khush/policy.conf` and run `khush-ctl reload`.

## Build

Requires Android NDK, Android SDK `build-tools` (`d8`), JDK 11+, Node.js/npm, `gcc`, and `zip`:

```bash
./build.sh                  # builds KHush-v0.1-release.zip
KHUSH_BUILD=debug ./build.sh
KHUSH_BUILD=all ./build.sh
```

Pass `KP_DIR=/path/to/KernelPatch` to bundle `khush.kpm`. To cross-build a GKI LKM locally:

```bash
make -C lkm KDIR=/path/to/kdir KMI=android16-6.12 all
cp lkm/khush.ko lkm/prebuilt/khush-android16-6.12.ko
```

More docs: [In-Tree Kernel Patch](patches/README.md) | [Contributing & Translations](CONTRIBUTING.md) | [Changelog](CHANGELOG.md) | [Security](SECURITY.md)

## License

- `GPL-2.0-or-later` ([LICENSES/GPL-2.0-or-later.txt](LICENSES/GPL-2.0-or-later.txt)): `core/`, `lkm/`, `patches/`
- `GPL-3.0-or-later` ([LICENSE](LICENSE)): `cli/`, `kpm/`, `module/`, `resolver/`, `tests/`, `webui/`, `build.sh`
- `SIL OFL 1.1` ([LICENSES/OFL-1.1.txt](LICENSES/OFL-1.1.txt)): bundled subset of Google Sans Flex Variable (`webui/src/assets/google-sans-flex.woff2`)
