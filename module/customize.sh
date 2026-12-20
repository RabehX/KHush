#!/system/bin/sh
# SPDX-License-Identifier: GPL-3.0-or-later
[ "$ARCH" != "arm64" ] && abort "KHush requires an arm64 device."

ui_print "- Installing KHush"

set_perm_recursive "$MODPATH" 0 0 0755 0644
set_perm "$MODPATH/bin/khush-ctl" 0 0 0755
set_perm "$MODPATH/bin/khush-resolver.dex" 0 0 0444
set_perm "$MODPATH/service.sh" 0 0 0755
set_perm "$MODPATH/uninstall.sh" 0 0 0755

mkdir -p /data/adb/khush
chmod 700 /data/adb/khush

if [ ! -f /data/adb/khush/policy.conf ]; then
    cat << 'EOF' > /data/adb/khush/policy.conf
# KHush policy (empty by default; add only user-chosen rules)
# watch=<pkg>[:spec]    spec: ipc | standard | strict | allow[,ipc|standard|strict] | 0xHEX
# hide=<pkg>            hidden for all watched apps (overrides allow)
# allow=<pkg>           extra visible app for isolation (allow) targets
# hidepath=</abs/path>
EOF
    chmod 600 /data/adb/khush/policy.conf
    ui_print "- Created empty policy at /data/adb/khush/policy.conf"
else
    ui_print "- Preserved existing /data/adb/khush/policy.conf"
fi

ui_print "- Reboot, then configure rules in the WebUI or policy.conf"
