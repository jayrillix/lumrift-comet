#!/usr/bin/env bash
# NP2kai: the libretro makefile leaves out the YMZ ADPCM sound files that the core calls
# (its CMake build has them). Add them next to the other ADPCM files.
set -euo pipefail
f=sdl/Makefile.common
grep -q "ymzadpcmc.c" "$f" && exit 0
sed -i 's|^\(\s*\)\$(NP2_PATH)/sound/adpcmg.c \\|&\n\1$(NP2_PATH)/sound/ymzadpcmc.c \\\n\1$(NP2_PATH)/sound/ymzadpcmg.c \\|' "$f"
grep -q "ymzadpcmc.c" "$f"
