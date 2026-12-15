#!/bin/sh
# Fetch the upstream engine at the pinned commits and apply Lumen's patches: ./apply.sh [target-dir]
set -eu
here=$(cd "$(dirname "$0")" && pwd); dst=${1:-lumen-engine}
manifest=$(awk '$1=="manifest"{print $2}' "$here/BASE")
[ -d "$dst/.git" ] || git clone -b ng https://github.com/minecraft-linux/mcpelauncher-manifest "$dst"
cd "$dst" && git checkout -q "$manifest" && git submodule update --init --recursive
for p in "$here"/patches/*.patch; do
    s=$(basename "$p" .patch)
    want=$(awk -v s="$s" '$1==s{print $2}' "$here/BASE")
    [ "$(git -C "$s" rev-parse HEAD)" = "$want" ] || { echo "$s is not at $want" >&2; exit 1; }
    git -C "$s" apply "$p" && echo "patched $s"
done
