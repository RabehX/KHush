#!/usr/bin/env bash
# SPDX-License-Identifier: GPL-3.0-or-later
set -euo pipefail

ROOT="$(cd "$(dirname "$0")" && pwd)"
KHUSH_BUILD="${KHUSH_BUILD:-release}"

if [ "$KHUSH_BUILD" = "all" ]; then
    KHUSH_BUILD=release "$0"
    KHUSH_BUILD=debug "$0"
    exit 0
fi

if [ "$KHUSH_BUILD" != "release" ] && [ "$KHUSH_BUILD" != "debug" ]; then
    echo "Invalid KHUSH_BUILD: '$KHUSH_BUILD' (expected release, debug, or all)" >&2
    exit 1
fi

DEBUG_FLAG=0
PREBUILT_DIR="$ROOT/lkm/prebuilt"
TEST_CFLAGS=""
if [ "$KHUSH_BUILD" = "debug" ]; then
    DEBUG_FLAG=1
    PREBUILT_DIR="$ROOT/lkm/prebuilt-debug"
    TEST_CFLAGS="-DKHUSH_DEBUG=1"
fi

PROP_FILE="$ROOT/module/module.prop"
CORE_HDR="$ROOT/core/core.h"
OUT_DIR="$ROOT/out"

VERSION="$(awk -F= '$1=="version"{print $2; exit}' "$PROP_FILE" | tr -d '\r')"
VERSION_CODE="$(awk -F= '$1=="versionCode"{print $2; exit}' "$PROP_FILE" | tr -d '\r')"

if ! [[ "$VERSION" =~ ^v(0|[1-9][0-9]*)\.(0|[1-9][0-9]*)(\.[1-9][0-9]*)?(-(alpha|beta|rc|tests)\.[1-9][0-9]*)?$ ]]; then
    echo "Invalid version in module.prop: '$VERSION' (use vX.Y or vX.Y.Z without trailing .0)" >&2
    exit 1
fi

CORE_VER="$(sed -n 's/^#define[[:space:]]\+KHUSH_VERSION[[:space:]]\+"\([^"]*\)"/\1/p' "$CORE_HDR" | head -n 1)"
if [ "$CORE_VER" != "${VERSION#v}" ]; then
    echo "Version mismatch: module.prop ($VERSION) vs core/core.h ($CORE_VER)" >&2
    exit 1
fi

BASE_VER="${VERSION#v}"
IS_PRERELEASE=0
if [[ "$BASE_VER" == *-* ]]; then
    IS_PRERELEASE=1
    BASE_VER="${BASE_VER%%-*}"
fi
IFS='.' read -r V_MAJ V_MIN V_PATCH <<< "$BASE_VER"
V_PATCH="${V_PATCH:-0}"
EXPECTED_CODE=$(( V_MAJ * 1000 + V_MIN * 10 + V_PATCH ))
if [ "$IS_PRERELEASE" -eq 0 ] && [ "$VERSION_CODE" -ne "$EXPECTED_CODE" ]; then
    echo "versionCode mismatch for $VERSION: got $VERSION_CODE, expected $EXPECTED_CODE" >&2
    exit 1
fi

SDK_DIR="${ANDROID_HOME:-${ANDROID_SDK_ROOT:-$HOME/Android/Sdk}}"
if [ -z "${NDK_BIN:-}" ]; then
    NDK_ROOT="${ANDROID_NDK_HOME:-${ANDROID_NDK_ROOT:-$(ls -d "$SDK_DIR"/ndk/* 2>/dev/null | sort -V | tail -n 1 || true)}}"
    [ -n "$NDK_ROOT" ] || { echo "Android NDK not found (set ANDROID_NDK_HOME or NDK_BIN)" >&2; exit 1; }
    NDK_BIN="$NDK_ROOT/toolchains/llvm/prebuilt/linux-x86_64/bin"
fi
if [ -z "${SDK_D8:-}" ]; then
    SDK_D8="$(ls "$SDK_DIR"/build-tools/*/d8 2>/dev/null | sort -V | tail -n 1 || true)"
    [ -n "$SDK_D8" ] || { echo "Android build-tools d8 not found (set ANDROID_HOME or SDK_D8)" >&2; exit 1; }
fi

export NDK_BIN
mkdir -p "$OUT_DIR" "$ROOT/dist"

BUILD_KPM=0
if [ -n "${KP_DIR:-}" ] && [ -d "$KP_DIR/kernel" ]; then
    BUILD_KPM=1
elif [ -d "$ROOT/../KernelPatch/kernel" ]; then
    KP_DIR="$ROOT/../KernelPatch"
    BUILD_KPM=1
fi

if [ "$BUILD_KPM" -eq 1 ]; then
    make -C "$ROOT/kpm" KP_DIR="$KP_DIR" NDK_BIN="$NDK_BIN" KHUSH_DEBUG="$DEBUG_FLAG" clean all
fi
make -C "$ROOT/lkm" NDK_BIN="$NDK_BIN" KHUSH_DEBUG="$DEBUG_FLAG" clean all
make -C "$ROOT/cli" NDK_BIN="$NDK_BIN" clean all

if [ -f "$ROOT/webui/package.json" ]; then
    if command -v npm >/dev/null 2>&1; then
        [ -d "$ROOT/webui/node_modules" ] || (cd "$ROOT/webui" && npm ci --no-audit --no-fund)
        (cd "$ROOT/webui" && npm run build)
    elif [ ! -f "$ROOT/module/webroot/index.html" ]; then
        echo "npm not found and module/webroot/ is not built" >&2
        exit 1
    fi
fi

rm -rf "$OUT_DIR/resolver"
mkdir -p "$OUT_DIR/resolver"
javac --release 11 -d "$OUT_DIR/resolver" "$ROOT/resolver/AidlCodeResolver.java"
"$SDK_D8" --min-api 30 --output "$OUT_DIR/resolver" \
    "$OUT_DIR/resolver/com/rabehx/khush/AidlCodeResolver.class"
mv "$OUT_DIR/resolver/classes.dex" "$ROOT/resolver/khush-resolver.dex"

if [ "$BUILD_KPM" -eq 1 ]; then
    KPM_DIS="$("$NDK_BIN/llvm-objdump" -d "$ROOT/kpm/khush.kpm")"
    if grep -E '\b[xw]18\b' <<< "$KPM_DIS"; then
        echo "Disallowed x18 register in KPM" >&2
        exit 1
    fi
    KPM_UNDEF="$("$NDK_BIN/llvm-nm" -u "$ROOT/kpm/khush.kpm")"
    if grep -qE '__arch_copy_|memcpy|memset' <<< "$KPM_UNDEF"; then
        echo "Disallowed libc symbol in KPM" >&2
        exit 1
    fi
fi

LKM_UNDEF="$("$NDK_BIN/llvm-nm" -u "$ROOT/lkm/khush.ko" | awk '{print $2}' | sort)"
EXPECTED_LKM_UNDEF="$(printf '%s\n' \
    _raw_spin_lock_irqsave \
    _raw_spin_unlock_irqrestore \
    register_kprobe \
    register_kretprobe \
    unregister_kprobe \
    unregister_kretprobe)"
if [ "$LKM_UNDEF" != "$EXPECTED_LKM_UNDEF" ]; then
    echo "Unexpected LKM undefined symbols:" >&2
    printf '%s\n' "$LKM_UNDEF" >&2
    exit 1
fi
LKM_SECS="$("$NDK_BIN/llvm-readelf" -S "$ROOT/lkm/khush.ko")"
grep -qE '\.plt.*AX' <<< "$LKM_SECS"
if [ "$KHUSH_BUILD" = "debug" ]; then
    grep -qa "debug=1 trace_seq=" "$ROOT/lkm/khush.ko"
else
    ! grep -qa "debug=1 trace_seq=" "$ROOT/lkm/khush.ko"
fi
CLI_PHDRS="$("$NDK_BIN/llvm-readelf" -l "$ROOT/cli/khush-ctl")"
grep -q "0x4000" <<< "$CLI_PHDRS"

gcc -O2 $TEST_CFLAGS -pthread -Wall -Wextra -Werror -I"$ROOT/core" \
    "$ROOT/tests/test_khush.c" \
    "$ROOT/core/policy.c" "$ROOT/core/binder.c" "$ROOT/core/ctl.c" \
    -o "$OUT_DIR/test_khush"
"$OUT_DIR/test_khush"

gcc -O2 -Wall -Wextra -Werror -I"$ROOT/core" \
    "$ROOT/tests/bench_khush.c" \
    "$ROOT/core/policy.c" "$ROOT/core/binder.c" "$ROOT/core/ctl.c" \
    -o "$OUT_DIR/bench_khush"

gcc -O2 -Wall -Wextra -Werror -Wframe-larger-than=2048 \
    "$ROOT/tests/check_symbol.c" -o "$OUT_DIR/check_symbol"
if [ -n "${VMLINUX:-}" ] && [ -f "$VMLINUX" ]; then
    "$OUT_DIR/check_symbol" "$ROOT/lkm/khush.ko" "$VMLINUX"
    for ko in "$PREBUILT_DIR"/khush-*.ko; do
        [ -f "$ko" ] && "$OUT_DIR/check_symbol" "$ko" "$VMLINUX"
    done
fi

for req in index.html assets/khush.js assets/style.css; do
    [ -f "$ROOT/module/webroot/$req" ] || { echo "Missing module/webroot/$req" >&2; exit 1; }
done

ZIP_NAME="KHush-${VERSION}-${KHUSH_BUILD}.zip"
ZIP_OUT="$ROOT/dist/$ZIP_NAME"
STAGE="$OUT_DIR/stage"

rm -rf "$STAGE" "$ZIP_OUT"
mkdir -p "$STAGE/bin"
cp -r "$ROOT/module/." "$STAGE/"
if [ "$KHUSH_BUILD" = "debug" ]; then
    sed -i \
        -e "s/^name=.*/name=KHush (Debug)/" \
        -e "s/^version=.*/version=${VERSION}-debug/" \
        -e "s/^description=.*/description=Debug build for bug reports. Switch back to release for daily use./" \
        "$STAGE/module.prop"
fi
cp "$ROOT/LICENSE" "$STAGE/"
if [ -d "$ROOT/LICENSES" ]; then
    cp -r "$ROOT/LICENSES" "$STAGE/"
fi
[ "$BUILD_KPM" -eq 1 ] && cp "$ROOT/kpm/khush.kpm" "$STAGE/bin/"
cp "$ROOT/lkm/khush.ko" "$STAGE/bin/"
for ko in "$PREBUILT_DIR"/khush-*.ko; do
    [ -f "$ko" ] && cp "$ko" "$STAGE/bin/"
done
cp "$ROOT/cli/khush-ctl" "$STAGE/bin/"
cp "$ROOT/resolver/khush-resolver.dex" "$STAGE/bin/"
chmod 755 "$STAGE/bin/khush-ctl" "$STAGE/service.sh" "$STAGE/customize.sh" "$STAGE/uninstall.sh"
chmod 444 "$STAGE/bin/khush-resolver.dex"

(cd "$STAGE" && zip -9qr "$ZIP_OUT" .)
rm -rf "$STAGE" "$ROOT/lkm/"*.o "$ROOT/kpm/"*.o

ls -lh "$ZIP_OUT"
