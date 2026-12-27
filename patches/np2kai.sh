#!/usr/bin/env bash
# NP2kai, three small build fixes.
set -euo pipefail
# 1. The libretro makefile leaves out the YMZ ADPCM sound files that the core calls (its CMake build
#    has them). Add them next to the other ADPCM files.
f=sdl/Makefile.common
if ! grep -q "ymzadpcmc.c" "$f"; then
    sed -i 's|^\(\s*\)\$(NP2_PATH)/sound/adpcmg.c \\|&\n\1$(NP2_PATH)/sound/ymzadpcmc.c \\\n\1$(NP2_PATH)/sound/ymzadpcmg.c \\|' "$f"
    grep -q "ymzadpcmc.c" "$f"
fi
# 2. The graphics card draws into a Windows window on any Windows build, but only the Windows program
#    has that window; the libretro core doesn't.
f=wab/cirrus_vga.c
grep -q "defined(_WIN32)\|defined(NP2_WIN)" "$f"
sed -i 's/defined(_WIN32)/defined(NP2_WIN)/' "$f"
# 3. It looks for symbolic links in a way Windows doesn't have.
f=sdl/dosio.c
grep -q "S_ISLNK" "$f"
grep -q "Windows has no lstat" "$f" || cat - "$f" > "$f.new" <<'C'
#if defined(_WIN32)  /* Windows has no lstat */
#include <sys/types.h>
#include <sys/stat.h>
#define lstat stat
#define S_ISLNK(m) 0
#endif
C
[ ! -f "$f.new" ] || mv "$f.new" "$f"
