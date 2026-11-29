#!/usr/bin/env bash
# Builds one libretro core for the Switch (libnx) as a static library, then Comet with it.
#   ./build-core.sh <name> <github repo> [subdir with the libretro makefile] [extra make args]
# SPDX-License-Identifier: MIT
set -euo pipefail
name="$1"; repo="$2"; sub="${3:-.}"; extra="${4:-}"
root=$(pwd)

fail() {
    echo "--- first errors ---"; grep -n -m 15 -iE "error:|undefined reference|fatal" "$2" || true; echo "---"
    tail -n 60 "$2"
    echo "::error title=$name::$1"
    exit 1
}

rm -rf core-src
git clone --depth 1 --recurse-submodules --shallow-submodules "https://github.com/$repo" core-src > /tmp/clone.log 2>&1 \
    || fail "clone failed" /tmp/clone.log
( cd core-src && git log -1 --format="$repo %H" ) > "comet-$name.source.txt"

cd "core-src/$sub"
mk=(make)
[ -f Makefile.libretro ] && mk=(make -f Makefile.libretro)
# shellcheck disable=SC2086
"${mk[@]}" platform=libnx -j"$(nproc)" $extra > /tmp/core.log 2>&1 || fail "core build failed" /tmp/core.log
lib=$(find . -name "*_libretro_libnx.a" | head -n 1)
[ -n "$lib" ] || fail "no _libretro_libnx.a produced" /tmp/core.log
cp "$lib" "$root/core-$name.a"
cd "$root"

make CORE="$name" CORE_LIB="$root/core-$name.a" -j"$(nproc)" > /tmp/comet.log 2>&1 || fail "Comet link failed" /tmp/comet.log
ls -la "comet-$name.nro"
