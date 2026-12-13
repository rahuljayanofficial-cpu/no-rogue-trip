#!/bin/sh
# Downloads the pinned upstream sources into third_party/ (never committed),
# checks their SHA-256, and applies this port's patches.
#   lib60870  https://github.com/mz-automation/lib60870  (GPL-3.0)
#   Mbed TLS  https://github.com/Mbed-TLS/mbedtls        (Apache-2.0 OR GPL-2.0-or-later),
#             2.28.10 with lib60870's dependencies/mbedtls_2.28_ssl_srv.c.patch (the default),
#             and 3.6.6, the 3.6 version lib60870's dependencies/README.md names (MBEDTLS=3).
set -e
ROOT="$(cd "$(dirname "$0")/.." && pwd)"
TP="$ROOT/third_party"
LIB60870_VER=2.4.1
LIB60870_SHA=d5708b9885c2c068ac9d9bae4696a624bd1d1d6645a1b1a9261c00274bc36c3a
MBEDTLS_VER=3.6.6
MBEDTLS_SHA=8fb65fae8dcae5840f793c0a334860a411f884cc537ea290ce1c52bb64ca007a
MBEDTLS2_VER=2.28.10
MBEDTLS2_SHA=19e5b81fdac0fe22009b9e2bdcd52d7dcafbf62bc67fc59cf0a76b5b5540d149
mkdir -p "$TP" && cd "$TP"

get() { # url file sha
  [ -f "$2" ] || curl -fsSL -o "$2" "$1"
  echo "$3  $2" | sha256sum -c - >/dev/null || { echo "checksum mismatch: $2" >&2; exit 1; }
}
get "https://codeload.github.com/mz-automation/lib60870/tar.gz/refs/tags/v$LIB60870_VER" lib60870-$LIB60870_VER.tar.gz $LIB60870_SHA
get "https://github.com/Mbed-TLS/mbedtls/releases/download/mbedtls-$MBEDTLS_VER/mbedtls-$MBEDTLS_VER.tar.bz2" mbedtls-$MBEDTLS_VER.tar.bz2 $MBEDTLS_SHA
get "https://github.com/Mbed-TLS/mbedtls/releases/download/mbedtls-$MBEDTLS2_VER/mbedtls-$MBEDTLS2_VER.tar.bz2" mbedtls-$MBEDTLS2_VER.tar.bz2 $MBEDTLS2_SHA

SRC="$TP/lib60870-$LIB60870_VER"
if [ ! -f "$SRC/.qnx-patched" ]; then
  rm -rf "$SRC"
  tar xzf lib60870-$LIB60870_VER.tar.gz
  DEP="$SRC/lib60870-C/dependencies"
  tar xjf mbedtls-$MBEDTLS_VER.tar.bz2 -C "$DEP"
  tar xjf mbedtls-$MBEDTLS2_VER.tar.bz2 -C "$DEP"
  patch --quiet "$DEP/mbedtls-$MBEDTLS2_VER/library/ssl_srv.c" "$DEP/mbedtls_2.28_ssl_srv.c.patch" && echo "applied mbedtls_2.28_ssl_srv.c.patch"
  for p in "$ROOT"/patches/*.patch; do
    (cd "$SRC" && patch -p1 --quiet < "$p") && echo "applied $(basename "$p")"
  done
  touch "$SRC/.qnx-patched"
fi
echo "lib60870 $LIB60870_VER + Mbed TLS $MBEDTLS2_VER and $MBEDTLS_VER ready in $SRC"
