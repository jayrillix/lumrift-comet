#!/usr/bin/env bash
# Moves one core in cores.list to the newest commit of its repository (Switch and PC together).
#   tools/update-core.sh <name>      e.g. tools/update-core.sh fceumm
# Riftplay players need the same version: Lumrift updates both platforms from the next release.
# SPDX-License-Identifier: MIT
set -euo pipefail
name="$1"
line=$(grep -E "^$name[[:space:]]*\|" cores.list) || { echo "no core named $name in cores.list"; exit 1; }
repo=$(echo "$line" | cut -d'|' -f2 | xargs)
old=$(echo "$line" | cut -d'|' -f3 | xargs)
new=$(git ls-remote "https://github.com/$repo" HEAD | cut -f1)
[ -n "$new" ] || { echo "couldn't reach $repo"; exit 1; }
[ "$new" = "$old" ] && { echo "$name is already at the newest commit"; exit 0; }
sed -i "s/$old/$new/" cores.list
echo "$name: $old -> $new"
