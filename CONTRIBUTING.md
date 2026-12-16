# Contributing

Contributions are welcome: bug fixes, OEM or kernel compatibility fixes, WebUI improvements, and translations.

## Project Layout

- `core/`: freestanding C engine shared by all backends (no libc calls)
- `lkm/`, `kpm/`, `patches/`: GKI LKM, APatch KPM, and in-tree kernel integration
- `cli/`: `khush-ctl` loader, policy sync, `inotify` watcher, and bugreport collector
- `webui/`: Svelte 5 WebUI and locale files (`webui/public/locales/`)

## Adding a Translation

1. Copy `webui/public/locales/en.json` to `webui/public/locales/<code>.json` (for example `fr.json`, `tr.json`, `ru.json`, `zh-CN.json`).
2. Translate the values only and keep all keys and `{name}` / `{n}` placeholders unchanged.
3. Register the locale in `webui/public/locales/index.json` (set `"dir": "rtl"` for right-to-left languages):

```json
{ "code": "fr", "name": "Français", "sub": "French", "dir": "ltr" }
```

4. Open a pull request. If you have Node.js installed, you can verify locally with `cd webui && npm run build`.

## Code Guidelines

- Keep `core/` freestanding and warning-free (`-Wall -Wextra -Werror -Wframe-larger-than=2048`), with no `printk` or libc symbols in LKM/KPM.
- Keep diagnostic code strictly under `#ifdef KHUSH_DEBUG` so release builds carry zero debug overhead.
- Never hardcode package names or hidden paths; KHush ships with an empty default policy.
- Keep `SPDX-License-Identifier` headers matching the directory (`GPL-2.0-or-later` in `core/`, `lkm/`, `patches/`; `GPL-3.0-or-later` elsewhere).

## Before Opening a Pull Request

Run the build and unit tests for both variants:

```bash
KHUSH_BUILD=all ./build.sh
```

For UI or translation-only changes, `cd webui && npm run build` is sufficient. Keep each pull request focused on one change.
