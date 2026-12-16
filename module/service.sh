#!/system/bin/sh
# SPDX-License-Identifier: GPL-3.0-or-later
umask 077

MODDIR="${0%/*}"
CTL="$MODDIR/bin/khush-ctl"
KPM="$MODDIR/bin/khush.kpm"
DEX="$MODDIR/bin/khush-resolver.dex"
LOG="/data/adb/khush/boot.log"

mkdir -p /data/adb/khush
chmod 700 /data/adb/khush

while [ "$(getprop sys.boot_completed)" != "1" ]; do
    sleep 1
done
sleep 2

UNAME_R="$(uname -r)"
KMAJ="${UNAME_R%%.*}"
KREST="${UNAME_R#*.}"
KMIN="${KREST%%.*}"
KMIN="${KMIN%%-*}"
KVER="${KMAJ}.${KMIN}"

AGEN=""
case "$UNAME_R" in
    *-android[0-9]*)
        _ATMP="${UNAME_R#*-android}"
        _ANUM="${_ATMP%%[!0-9]*}"
        [ -n "$_ANUM" ] && AGEN="android${_ANUM}"
        ;;
esac
KMI=""
[ -n "$AGEN" ] && KMI="${AGEN}-${KVER}"

echo "khush boot: uname=$UNAME_R kver=$KVER kmi=${KMI:-none}" > "$LOG"
chmod 600 "$LOG"

LOADED=0
is_loaded() {
    [ "$LOADED" -eq 1 ] && return 0
    if "$CTL" status >/dev/null 2>&1; then
        LOADED=1
        return 0
    fi
    return 1
}

TRIED=""
try_load_ko() {
    KO="$1"
    [ -f "$KO" ] || return 1
    case " $TRIED " in
        *" $KO "*) return 1 ;;
    esac
    TRIED="$TRIED $KO"
    echo "trying LKM: $KO" >> "$LOG"
    if "$CTL" insmod "$KO" >> "$LOG" 2>&1 && is_loaded; then
        return 0
    fi
    return 1
}

if ! is_loaded && [ -n "$KMI" ]; then
    try_load_ko "$MODDIR/bin/khush-${KMI}.ko" || true
fi

if ! is_loaded; then
    try_load_ko "$MODDIR/bin/khush-${KVER}.ko" || true
fi

if ! is_loaded; then
    for KO in "$MODDIR"/bin/khush-*-"${KVER}".ko; do
        [ -f "$KO" ] || continue
        try_load_ko "$KO" && break || true
    done
fi

if ! is_loaded && [ -f "$KPM" ]; then
    echo "trying KPM: $KPM" >> "$LOG"
    "$CTL" load "$KPM" >> "$LOG" 2>&1 || true
    is_loaded || true
fi

if ! is_loaded && [ "$KVER" = "5.10" ]; then
    try_load_ko "$MODDIR/bin/khush.ko" || true
fi

if is_loaded; then
    echo "backend active: $("$CTL" status 2>/dev/null)" >> "$LOG"
    APP_PROC="/system/bin/app_process64"
    [ -x "$APP_PROC" ] || APP_PROC="/system/bin/app_process"
    CODES_OUT="$(CLASSPATH="$DEX" "$APP_PROC" /system/bin com.rabehx.khush.AidlCodeResolver 2>/dev/null | \
        "$CTL" apply-codes - 2>&1 || true)"
    echo "codes: ${CODES_OUT:-none}" >> "$LOG"
    "$CTL" reload >> "$LOG" 2>&1 || true
    if command -v nohup >/dev/null 2>&1; then
        nohup "$CTL" watch-daemon </dev/null >/dev/null 2>&1 &
    else
        ("$CTL" watch-daemon </dev/null >/dev/null 2>&1 &)
    fi
else
    echo "backend unreachable after all loaders" >> "$LOG"
fi

exit 0
