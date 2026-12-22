#!/usr/bin/env bash
# Copies the shared libraries a Linux program needs into <dir>/lib, so it runs on a Steam Deck
# (SteamOS has no apt to install SDL2_ttf and friends). The program finds them through its
# rpath ($ORIGIN/lib). Needs patchelf. Libraries every Linux already has, and the graphics and sound drivers'
# own (which must match the machine), stay out, along with everything they pull in: the same
# list AppImages leave out.
#   tools/bundle-libs.sh <dir> <program>...
# SPDX-License-Identifier: MIT
set -euo pipefail
dir="$1"; shift
mkdir -p "$dir/lib"
skip='^(ld-linux.*|linux-vdso.*|libc|libm|libdl|libpthread|librt|libresolv|libutil|libnsl|libanl|libstdc\+\+|libgcc_s|libGL|libGLX|libGLdispatch|libEGL|libOpenGL|libGLES.*|libgbm|libdrm|libX11|libX11-xcb|libxcb.*|libXext|libXau|libXdmcp|libXi|libXrandr|libXcursor|libXfixes|libXrender|libXss|libXxf86vm|libxkbcommon|libwayland-.*|libdecor-0|libasound|libpulse.*|libjack|libpipewire.*|libdbus-1|libsystemd|libudev|libusb-1\.0|libz|libuuid|libblkid|libmount|libselinux|libcap|libexpat|libfontconfig|libffi|libglib-2\.0|libgobject-2\.0|libgio-2\.0)$'
declare -A seen
# Where the dynamic linker finds a library by name, on this (build) machine.
where() { ldconfig -p | awk -v n="$1" '$1 == n && /x86-64|AArch64|aarch64/ {print $NF; exit}'; }
walk() {
    local f="$1" n path stem
    for n in $(readelf -d "$f" | awk -F'[][]' '/NEEDED/{print $2}'); do
        [ -n "${seen[$n]:-}" ] && continue
        seen[$n]=1
        stem=${n%%.so*}
        [[ "$stem" =~ $skip ]] && continue
        path=$(where "$n")
        [ -n "$path" ] || { echo "bundle-libs: can't find $n" >&2; exit 1; }
        cp -L "$path" "$dir/lib/$n"
        patchelf --set-rpath '$ORIGIN' "$dir/lib/$n"  # its own needs come from lib/ too
        walk "$path"
    done
}
for p in "$@"; do walk "$p"; done
ls "$dir/lib"
