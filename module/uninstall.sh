#!/system/bin/sh
# SPDX-License-Identifier: GPL-3.0-or-later
MODDIR="${0%/*}"

if [ -f /data/adb/khush/watch.pid ]; then
    WPID="$(cat /data/adb/khush/watch.pid 2>/dev/null)"
    case "$WPID" in
        ''|*[!0-9]*) ;;
        *)
            if tr '\0' ' ' < "/proc/$WPID/cmdline" 2>/dev/null | grep -q "khush-ctl.*watch-daemon"; then
                kill "$WPID" >/dev/null 2>&1 || true
            fi
            ;;
    esac
fi

rmmod khush >/dev/null 2>&1 || true
[ -x "$MODDIR/bin/khush-ctl" ] && "$MODDIR/bin/khush-ctl" disable >/dev/null 2>&1 || true
rm -rf /data/adb/khush
