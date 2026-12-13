#!/usr/bin/env bash
# Gets one libretro core's source at the exact commit in cores.list (into core-src/), with
# Comet's patches for it, and writes comet-<name>.source.txt ("<repo> <commit>").
# Used by the Switch build (build-core.sh) and the Windows build (build-core-win.sh) alike, so
# both platforms run the very same emulator: Riftplay between a Switch and a PC depends on it.
#   ./fetch-core.sh <name> <github repo> <commit>
# SPDX-License-Identifier: MIT
set -euo pipefail
name="$1"; repo="$2"; sha="$3"
root=$(pwd)
rm -rf core-src
mkdir core-src
(
    cd core-src
    git init -q
    git remote add origin "https://github.com/$repo"
    git fetch -q --depth 1 origin "$sha"
    git checkout -q FETCH_HEAD
    # Like a recursive clone: a broken link deep inside (a submodule's own submodule) doesn't stop it.
    git submodule update -q --init --recursive --depth 1 || git submodule update -q --init --recursive || true
) > /tmp/clone.log 2>&1 || { echo "::error title=$name::couldn't get $repo at $sha"; tail -n 30 /tmp/clone.log; exit 1; }
echo "$repo $sha" > "comet-$name.source.txt"
# A few cores need small fixes (patches/<name>.sh); each fix checks the file it changes first.
if [ -f "patches/$name.sh" ]; then
    ( cd core-src && bash "$root/patches/$name.sh" ) || { echo "::error title=$name::patching $name failed"; exit 1; }
fi
