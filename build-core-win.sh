#!/usr/bin/env bash
# Builds one libretro core for Windows (x86_64 DLL, MSYS2 UCRT64) from the same commit and
# patches as the Switch build, for Lumrift Comet on PC (Milky Way's Store installs it).
# Gives <name>_libretro.dll.zip: the DLL, and <name>_libretro.source.txt naming its commit.
#   ./build-core-win.sh <name> <github repo> <commit> [folder with the libretro makefile] [make args]
#   (CORE_CMAKE in the environment: build with CMake and these options instead)
# SPDX-License-Identifier: MIT
set -euo pipefail
name="$1"; repo="$2"; sha="$3"; sub="${4:-.}"; extra="${5:-}"
root=$(pwd)
fail() {
    echo "--- first errors ---"; grep -n -m 15 -iE "error:|undefined reference|fatal" "$2" || true; echo "---"
    tail -n 60 "$2"
    echo "::error title=$name (Windows)::$1"
    exit 1
}
# PPSSPP's libretro makefile doesn't link on Windows (libretro builds it with CMake instead). As a
# 3D system it wouldn't stay in step between a Switch and a PC anyway, so Milky Way keeps getting
# it from libretro's buildbot.
if [ "$name" = ppsspp ]; then echo "$name: not built for Windows (Milky Way uses libretro's build)"; exit 0; fi
bash fetch-core.sh "$name" "$repo" "$sha"
cd "core-src/$sub"
if [ -n "${CORE_CMAKE:-}" ]; then
    # shellcheck disable=SC2086
    { cmake -G "MSYS Makefiles" -S . -B build-win -DCMAKE_BUILD_TYPE=Release $CORE_CMAKE \
        && cmake --build build-win -j"$(nproc)"; } > /tmp/core.log 2>&1 || fail "core build failed" /tmp/core.log
else
    mk=(make)
    [ -f Makefile.libretro ] && mk=(make -f Makefile.libretro)
    win=()
    # Mupen64Plus-Next only sets up its 64-bit Windows build (dynarec, nasm -f win64) for MINGW64;
    # UCRT64 is the same 64-bit MinGW.
    [ "$name" = mupen64plus_next ] && win=("MSYSTEM=MINGW64")
    # shellcheck disable=SC2086
    "${mk[@]}" platform=win -j"$(nproc)" $extra "${win[@]}" > /tmp/core.log 2>&1 || fail "core build failed" /tmp/core.log
fi
dll=$(find "$(pwd)" -name "*_libretro.dll" | head -n 1)
[ -n "$dll" ] || fail "no _libretro.dll produced" /tmp/core.log
cd "$root"
mkdir -p out-win
cp "$dll" "out-win/${name}_libretro.dll"
strip "out-win/${name}_libretro.dll" 2>/dev/null || true
cp "comet-$name.source.txt" "out-win/${name}_libretro.source.txt"
# Anything it needs beyond Windows itself has to ship with Comet: list it in the log.
echo "DLLs ${name} uses:"; objdump -p "out-win/${name}_libretro.dll" | grep "DLL Name" || true
( cd out-win && zip -q -9 "../${name}_libretro.dll.zip" "${name}_libretro.dll" "${name}_libretro.source.txt" )
ls -la "${name}_libretro.dll.zip"
