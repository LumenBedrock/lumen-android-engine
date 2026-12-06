#!/bin/sh
# Fetches the third-party files the Windows build needs (see SOURCES.txt), checks their sha256, and unpacks them where
# CMakeLists.txt expects them. Then builds the curl + OpenSSL + nghttp2 DLLs from source (curl/build.sh).
# Needs: curl, sha256sum, tar with zstd, MinGW-w64 GCC, cmake, ninja, perl.
# usage: third_party/fetch.sh
set -e
T=$(cd "$(dirname "$0")" && pwd)
mkdir -p "$T/dl"
get() { # url sha256 file
    [ -f "$T/dl/$3" ] || curl -fL --retry 3 -o "$T/dl/$3.part" "$1"
    [ -f "$T/dl/$3.part" ] && mv "$T/dl/$3.part" "$T/dl/$3"
    echo "$2  $T/dl/$3" | sha256sum -c -
}
get https://github.com/libsdl-org/SDL/releases/download/release-3.4.20/SDL3-devel-3.4.20-mingw.tar.gz \
    d2d3bf3fb97a90b22e908a306d7362631ef1bab229d988fe6669595dc29cd9ed SDL3-devel-3.4.20-mingw.tar.gz
get https://repo.msys2.org/mingw/ucrt64/mingw-w64-ucrt-x86_64-angleproject-2.1.r25748.890b5d8f-6-any.pkg.tar.zst \
    3c184061a3a3ef6478055e11eb786e20c40e62c1c239a1d65bf1399b7e2e7113 angleproject.pkg.tar.zst
get https://curl.se/download/curl-8.21.0.tar.xz aa1b66a70eace83dc624508745646c08ae561de512ab403adffb93ac87fc72e6 curl-8.21.0.tar.xz
get https://github.com/openssl/openssl/releases/download/openssl-3.5.7/openssl-3.5.7.tar.gz \
    a8c0d28a529ca480f9f36cf5792e2cd21984552a3c8e4aa11a24aa31aeac98e8 openssl-3.5.7.tar.gz
get https://github.com/nghttp2/nghttp2/releases/download/v1.66.0/nghttp2-1.66.0.tar.xz \
    00ba1bdf0ba2c74b2a4fe6c8b1069dc9d82f82608af24442d430df97c6f9e631 nghttp2-1.66.0.tar.xz

# SDL3: the MinGW development package as released
[ -d "$T/SDL3-3.4.20" ] || tar -xzf "$T/dl/SDL3-devel-3.4.20-mingw.tar.gz" -C "$T"

# ANGLE: libEGL.dll + libGLESv2.dll out of the MSYS2 package
if [ ! -f "$T/angle/libGLESv2.dll" ]; then
    W=$(mktemp -d)
    tar --zstd -xf "$T/dl/angleproject.pkg.tar.zst" -C "$W"
    mkdir -p "$T/angle"
    cp "$W/ucrt64/bin/libEGL.dll" "$W/ucrt64/bin/libGLESv2.dll" "$T/angle/"
    rm -rf "$W"
fi

# curl + OpenSSL + nghttp2 from source (reads the archives in dl/)
if [ ! -f "$T/curl/bin/libcurl.dll" ]; then
    W=$(mktemp -d)
    "$T/curl/build.sh" "$W" "$T/curl"
    rm -rf "$W"
fi
echo "third_party ready"
