#!/bin/sh
# How third_party/curl was built (2026-12-06): curl 8.21.0 + OpenSSL 3.5.7 + nghttp2 1.66.0, the versions of the Linux
# engine's daily runtime (flatpak org.kde.Platform 6.10), so TLS ClientHello and HTTP/2 look the same as on Linux.
# Usage: build.sh <empty work dir> [output dir, default: this folder]   (archives from ../dl; MinGW-w64 GCC, cmake, ninja, perl)
set -e
W=$(realpath "$1"); D=$(realpath "$(dirname "$0")/../dl"); OUT=$(realpath "${2:-$(dirname "$0")}")
TC=$(realpath "$(dirname "$0")/../../toolchain-mingw.cmake")
cd "$W" && for a in openssl-3.5.7.tar.gz curl-8.21.0.tar.xz nghttp2-1.66.0.tar.xz; do tar xf "$D/$a"; done
mkdir -p stage/include stage/lib stage/bin

# OpenSSL: Windows default dirs (prefix + openssldir end up concatenated into a path that cannot exist, so no config is
# ever read; curl is also built not to load one)
(cd openssl-3.5.7 && ./Configure mingw64 --cross-compile-prefix=x86_64-w64-mingw32- "--prefix=C:/Program Files/OpenSSL" \
  "--openssldir=C:/Program Files/Common Files/SSL" --libdir=lib shared no-tests no-docs -O2 && make -j"$(nproc)" build_libs)
cp -r openssl-3.5.7/include/openssl stage/include/
cp openssl-3.5.7/libssl.dll.a openssl-3.5.7/libcrypto.dll.a stage/lib/ && cp openssl-3.5.7/libssl-3-x64.dll openssl-3.5.7/libcrypto-3-x64.dll stage/bin/

export CFLAGS="-ffile-prefix-map=$W/="   # no build folder paths in the DLLs (assert messages)
cmake -S nghttp2-1.66.0 -B nghttp2-build -G Ninja -DCMAKE_TOOLCHAIN_FILE="$TC" -DCMAKE_BUILD_TYPE=Release -DCMAKE_INSTALL_PREFIX="$W/stage" \
  -DENABLE_LIB_ONLY=ON -DBUILD_SHARED_LIBS=ON -DBUILD_STATIC_LIBS=OFF -DENABLE_DOC=OFF -DBUILD_TESTING=OFF
ninja -C nghttp2-build install

cmake -S curl-8.21.0 -B curl-build -G Ninja -DCMAKE_TOOLCHAIN_FILE="$TC" -DCMAKE_BUILD_TYPE=Release -DCMAKE_INSTALL_PREFIX="$W/curl-inst" \
  -DCMAKE_FIND_ROOT_PATH="$W/stage;/usr/x86_64-w64-mingw32" -DBUILD_SHARED_LIBS=ON -DBUILD_STATIC_LIBS=OFF -DBUILD_CURL_EXE=ON \
  -DBUILD_TESTING=OFF -DBUILD_LIBCURL_DOCS=OFF -DBUILD_MISC_DOCS=OFF -DENABLE_CURL_MANUAL=OFF -DCURL_USE_PKGCONFIG=OFF \
  -DCURL_USE_OPENSSL=ON -DCURL_USE_SCHANNEL=OFF -DOPENSSL_ROOT_DIR="$W/stage" -DOPENSSL_INCLUDE_DIR="$W/stage/include" \
  -DLIB_EAY="$W/stage/lib/libcrypto.dll.a" -DSSL_EAY="$W/stage/lib/libssl.dll.a" -DCURL_DISABLE_OPENSSL_AUTO_LOAD_CONFIG=ON \
  -DUSE_NGHTTP2=ON -DNGHTTP2_INCLUDE_DIR="$W/stage/include" -DNGHTTP2_LIBRARY="$W/stage/lib/libnghttp2.dll.a" \
  -DCURL_ZLIB=OFF -DCURL_BROTLI=OFF -DCURL_ZSTD=OFF -DCURL_USE_LIBPSL=OFF -DCURL_USE_LIBSSH2=OFF -DCURL_USE_LIBSSH=OFF \
  -DUSE_LIBIDN2=OFF -DUSE_WIN32_IDN=OFF -DCURL_DISABLE_LDAP=ON -DCURL_CA_BUNDLE=none -DCURL_CA_PATH=none -DCURL_CA_FALLBACK=OFF
ninja -C curl-build install

mkdir -p "$OUT/bin" "$OUT/lib" "$OUT/include"
cp -r curl-inst/include/curl "$OUT/include/" && cp curl-inst/lib/libcurl.dll.a "$OUT/lib/"
cp curl-inst/bin/libcurl.dll stage/bin/libssl-3-x64.dll stage/bin/libcrypto-3-x64.dll stage/bin/libnghttp2.dll "$OUT/bin/"
cp curl-8.21.0/COPYING "$OUT/COPYING-curl" && cp openssl-3.5.7/LICENSE.txt "$OUT/LICENSE-openssl.txt" && cp nghttp2-1.66.0/COPYING "$OUT/COPYING-nghttp2"
