#!/usr/bin/env bash
# Builds one libretro core for the Switch (libnx) as a static library, then Comet with it.
#   ./build-core.sh <name> <github repo> <commit> [subdir with the libretro makefile] [extra make args]
# SPDX-License-Identifier: MIT
set -euo pipefail
name="$1"; repo="$2"; sha="$3"; sub="${4:-.}"; extra="${5:-}"
root=$(pwd)

fail() {
    echo "--- first errors ---"; grep -n -m 15 -iE "error:|undefined reference|fatal" "$2" || true; echo "---"
    tail -n 60 "$2"
    echo "::error title=$name::$1"
    exit 1
}

# libretro-common: helper code that statically linked cores expect the player to provide
# (files, paths, strings). MIT-style license; see lc/LICENSE after this runs.
if [ ! -d lc ]; then
    git clone --depth 1 https://github.com/libretro/libretro-common lc-src > /tmp/lc.log 2>&1 || fail "libretro-common clone failed" /tmp/lc.log
    mkdir -p lc lc-include
    cp -r lc-src/include/. lc-include/
    for f in compat/compat_strl.c compat/compat_posix_string.c compat/compat_strcasestr.c compat/fopen_utf8.c \
             encodings/encoding_utf.c encodings/encoding_crc32.c file/file_path.c file/file_path_io.c file/retro_dirent.c \
             streams/file_stream.c streams/file_stream_transforms.c streams/memory_stream.c \
             string/stdstring.c vfs/vfs_implementation.c time/rtime.c lists/string_list.c lists/dir_list.c \
             memmap/memalign.c formats/png/rpng.c streams/trans_stream.c streams/trans_stream_zlib.c streams/trans_stream_pipe.c; do
        cp "lc-src/$f" lc/
        cp lc-src/"$(dirname "$f")"/*.h lc/ 2>/dev/null || true  # private headers next to the file
    done
    cp lc-src/LICENSE* lc/ 2>/dev/null || true
    ( cd lc-src && git log -1 --format="libretro/libretro-common %H" ) > lc/SOURCE.txt
fi

# rcheevos (RetroAchievements, MIT), compiled into Comet.
if [ ! -d rc ]; then
    tag=v12.5.0  # pinned: the project is moving its files around, so a newer one needs a look first
    git clone --depth 1 --branch "$tag" https://github.com/RetroAchievements/rcheevos rc > /tmp/rc.log 2>&1 || fail "rcheevos clone failed" /tmp/rc.log
    echo "RetroAchievements/rcheevos $tag" > rc/SOURCE.txt
fi

# SameBoy turns its start-up programs into C with hexdump, which the build image doesn't have.
if [ "$name" = sameboy ] && ! command -v hexdump > /dev/null; then
    { apt-get update && { apt-get install -y bsdextrautils || apt-get install -y bsdmainutils; }; } > /tmp/apt.log 2>&1 || fail "hexdump couldn't be installed" /tmp/apt.log
fi

# The core at the exact commit cores.list gives it, with Comet's patches (same as the PC build).
bash fetch-core.sh "$name" "$repo" "$sha"
cd "core-src/$sub"
if [ -n "${CORE_CMAKE:-}" ]; then
    # CMake cores: devkitPro's Switch toolchain plus the core's own options. mGBA brings its own
    # toolchain file, TIC-80 expects its folder to be called build, and both need newlib's help.
    tool="$DEVKITPRO/cmake/Switch.cmake"; bdir=build-nx; more=(); shim=""
    case "$name" in
        mgba) tool=src/platform/switch/CMakeToolchain.txt; more=(-DNSWITCH=ON); shim="-D_GNU_SOURCE -include $root/patches/switch-cmake.h" ;;
        tic80) bdir=build; shim="-D_GNU_SOURCE -include $root/patches/switch-cmake.h -D__SWITCH__" ;;
    esac
    [ -z "$shim" ] || more+=("-DLIBRETRO_STATIC=ON" "-DCMAKE_C_FLAGS=$shim" "-DCMAKE_C_FLAGS_RELEASE=-O2 -DNDEBUG $shim")
    # shellcheck disable=SC2086
    { cmake -S . -B "$bdir" -DCMAKE_TOOLCHAIN_FILE="$tool" -DCMAKE_BUILD_TYPE=Release $CORE_CMAKE "${more[@]}" \
        && cmake --build "$bdir" -j"$(nproc)"; } > /tmp/core.log 2>&1 || fail "core build failed" /tmp/core.log
else
    mk=(make)
    [ -f Makefile.libretro ] && mk=(make -f Makefile.libretro)
    # shellcheck disable=SC2086
    "${mk[@]}" platform=libnx -j"$(nproc)" $extra > /tmp/core.log 2>&1 || fail "core build failed" /tmp/core.log
fi
lib=$(find . -name "*_libretro_libnx.a" | head -n 1)
[ -n "$lib" ] || [ -z "${CORE_CMAKE:-}" ] || lib=$(find "$bdir" -name "*libretro*.a" | head -n 1)
[ -n "$lib" ] || fail "no _libretro_libnx.a produced" /tmp/core.log
cp "$lib" "$root/core-$name.a"
cd "$root"

# Link. Some cores need more libretro-common helpers than the default set (zip reading, MD5,
# networking...): find the files that define what's missing, add them, and try again.
for attempt in 1 2 3 4 5; do
    if make CORE="$name" CORE_LIB="$root/core-$name.a" CORE_SOURCE="$repo@$sha" -j"$(nproc)" > /tmp/comet.log 2>&1; then
        ls -la "comet-$name.nro"
        exit 0
    fi
    missing=$(grep -o "undefined reference to \`[A-Za-z0-9_]*'" /tmp/comet.log | sed "s/.*\`//; s/'//" | sort -u || true)
    [ -z "$missing" ] && break
    added=0
    for sym in $missing; do
        # a function or a variable (zlib_backend) defined at the top level of a file
        f=$(grep -rnE "^[A-Za-z_][^;]*[ *]$sym\s*(\(|=|\[)" lc-src --include=*.c | grep -v -e "^[^:]*:[0-9]*:extern" \
            | grep -v -e test -e samples | head -n 1 | cut -d: -f1 || true)
        [ -n "$f" ] || continue
        # lc_ prefix: a file named like one of Comet's own (md5.c in RetroAchievements) would
        # otherwise build to the same object file and replace it.
        base="lc_$(basename "$f")"
        if [ ! -f "lc/$base" ]; then
            cp "$f" "lc/$base"
            cp "$(dirname "$f")"/*.h "$(dirname "$f")"/*.inc lc/ 2>/dev/null || true
            echo "attempt $attempt: added ${f#lc-src/} (for $sym)"
            added=1
        fi
    done
    [ $added = 0 ] && break
done
fail "Comet link failed" /tmp/comet.log
