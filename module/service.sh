#!/system/bin/sh
# SPDX-License-Identifier: GPL-3.0-or-later
umask 077

MODDIR="${0%/*}"
CTL="$MODDIR/bin/khush-ctl"
KPM="$MODDIR/bin/khush.kpm"
DEX="$MODDIR/bin/khush-resolver.dex"
LOG="/data/adb/khush/boot.log"
ERR_LOG="/data/adb/khush/resolver.err"

mkdir -p /data/adb/khush
chmod 700 /data/adb/khush

load_android_env() {
    export ANDROID_ROOT="${ANDROID_ROOT:-/system}"
    export ANDROID_DATA="${ANDROID_DATA:-/data}"
    export ANDROID_STORAGE="${ANDROID_STORAGE:-/storage}"
    export ANDROID_ART_ROOT="${ANDROID_ART_ROOT:-/apex/com.android.art}"
    export ANDROID_I18N_ROOT="${ANDROID_I18N_ROOT:-/apex/com.android.i18n}"
    export ANDROID_TZDATA_ROOT="${ANDROID_TZDATA_ROOT:-/apex/com.android.tzdata}"

    if [ -z "${BOOTCLASSPATH:-}" ] && [ -r /init.environ.rc ]; then
        while read -r _kw _var _val; do
            [ "$_kw" = "export" ] || continue
            case "$_var" in
                BOOTCLASSPATH|DEX2OATBOOTCLASSPATH|SYSTEMSERVERCLASSPATH|STANDALONE_SYSTEMSERVER_JARS|ANDROID_ROOT|ANDROID_DATA|ANDROID_STORAGE|ANDROID_ART_ROOT|ANDROID_I18N_ROOT|ANDROID_TZDATA_ROOT|ANDROID_ASSETS)
                    eval "export ${_var}=\"\${${_var}:-\$_val}\""
                    ;;
            esac
        done < /init.environ.rc
    fi

    if [ -z "${BOOTCLASSPATH:-}" ]; then
        _ZPID=""
        for _p in $(pidof zygote64 2>/dev/null) $(pidof system_server 2>/dev/null) $(pidof zygote 2>/dev/null); do
            [ -r "/proc/${_p}/environ" ] && { _ZPID="$_p"; break; }
        done
        if [ -n "$_ZPID" ]; then
            while IFS='=' read -r _k _v; do
                case "$_k" in
                    BOOTCLASSPATH|DEX2OATBOOTCLASSPATH|SYSTEMSERVERCLASSPATH|STANDALONE_SYSTEMSERVER_JARS|ANDROID_ROOT|ANDROID_DATA|ANDROID_STORAGE|ANDROID_ART_ROOT|ANDROID_I18N_ROOT|ANDROID_TZDATA_ROOT|ANDROID_ASSETS)
                        [ -n "$_v" ] && export "${_k}=${_v}"
                        ;;
                esac
            done <<EOF
$(tr '\0' '\n' < "/proc/${_ZPID}/environ" 2>/dev/null)
EOF
        fi
    fi
}

codes_applied_ok() {
    case "$1" in
        *"applied_codes="[1-9]*) return 0 ;;
        *) return 1 ;;
    esac
}

run_resolver_pass() {
    for _ap in /system/bin/app_process64 /system/bin/app_process; do
        [ -x "$_ap" ] || continue
        CODES_OUT="$(CLASSPATH="$DEX" "$_ap" /system/bin com.rabehx.khush.AidlCodeResolver 2>>"$ERR_LOG" | \
            "$CTL" apply-codes - 2>&1 || true)"
        codes_applied_ok "$CODES_OUT" && return 0
    done
    for _vm in /apex/com.android.art/bin/dalvikvm64 /system/bin/dalvikvm64 \
               /apex/com.android.art/bin/dalvikvm /system/bin/dalvikvm; do
        [ -x "$_vm" ] || continue
        CODES_OUT="$(CLASSPATH="$DEX" "$_vm" -cp "$DEX" com.rabehx.khush.AidlCodeResolver 2>>"$ERR_LOG" | \
            "$CTL" apply-codes - 2>&1 || true)"
        codes_applied_ok "$CODES_OUT" && return 0
    done
    return 1
}

resolve_aidl_codes() {
    chmod 444 "$DEX" 2>/dev/null || true
    load_android_env
    : > "$ERR_LOG"
    chmod 600 "$ERR_LOG" 2>/dev/null || true
    CODES_OUT=""
    if ! run_resolver_pass; then
        sleep 3
        run_resolver_pass || true
    fi
    if codes_applied_ok "$CODES_OUT"; then
        rm -f "$ERR_LOG"
        return 0
    fi
    return 1
}

if [ "${1:-}" = "--resolve-codes" ]; then
    if resolve_aidl_codes; then
        echo "$CODES_OUT"
        exit 0
    fi
    echo "${CODES_OUT:-applied_codes=0}"
    exit 1
fi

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

WANT_PROP_VER="$(awk -F= '$1=="version"{print $2; exit}' "$MODDIR/module.prop" 2>/dev/null | tr -d '\r')"
WANT_DEBUG=0
case "$WANT_PROP_VER" in
    *-debug) WANT_DEBUG=1 ;;
esac
WANT_CORE_VER="${WANT_PROP_VER#v}"
WANT_CORE_VER="${WANT_CORE_VER%-debug}"

if is_loaded; then
    CUR_ST="$("$CTL" status 2>/dev/null || true)"
    GOT_DEBUG=0
    case " $CUR_ST " in
        *" debug=1 "*) GOT_DEBUG=1 ;;
    esac
    MISMATCH=0
    [ "$GOT_DEBUG" -ne "$WANT_DEBUG" ] && MISMATCH=1
    if [ -n "$WANT_CORE_VER" ]; then
        case " $CUR_ST " in
            *" ver=${WANT_CORE_VER} "*) ;;
            *) MISMATCH=1 ;;
        esac
    fi
    if [ "$MISMATCH" -eq 1 ]; then
        echo "loaded kernel module mismatches package ($WANT_PROP_VER); reloading" >> "$LOG"
        case " $CUR_ST " in
            *" backend=lkm "*)
                if rmmod khush >> "$LOG" 2>&1; then
                    LOADED=0
                else
                    echo "warning: rmmod failed; full reboot required to switch kernel module build" >> "$LOG"
                fi
                ;;
            *)
                echo "warning: full reboot required to switch kernel backend build" >> "$LOG"
                ;;
        esac
    fi
fi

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
    resolve_aidl_codes || true
    echo "codes: ${CODES_OUT:-none}" >> "$LOG"
    if ! codes_applied_ok "$CODES_OUT" && [ -s "$ERR_LOG" ]; then
        echo "resolver_err:" >> "$LOG"
        head -n 12 "$ERR_LOG" >> "$LOG" 2>/dev/null || true
    fi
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
