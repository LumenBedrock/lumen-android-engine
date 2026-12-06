#!/bin/sh
# Gets the upstream mcpelauncher components at the exact commits this repo pins (git submodules), applies our
# changes to them (patches/, listed in MODIFICATIONS.md), and fetches the third-party files (lumen-android-win/third_party).
# usage: ./setup.sh   (then see README.md "Build")
set -e
cd "$(dirname "$0")"
git submodule update --init --recursive
for p in patches/*.patch; do
    d=$(basename "$p" .patch | tr _ /)   # mcpelauncher-linker_bionic.patch -> mcpelauncher-linker/bionic
    if git -C "$d" apply --check "$PWD/$p" 2>/dev/null; then
        git -C "$d" apply "$PWD/$p"
        echo "patched $d"
    else
        echo "skipped $d (already applied, or does not apply)"
    fi
done
lumen-android-win/third_party/fetch.sh
