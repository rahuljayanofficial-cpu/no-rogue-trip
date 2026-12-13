#!/bin/sh
# Downloads the pinned upstream sources into third_party/ (never committed),
# checks their SHA-256, and applies this port's patches.
#   lib60870  https://github.com/mz-automation/lib60870  (GPL-3.0)
#   Mbed TLS  https://github.com/Mbed-TLS/mbedtls        (Apache-2.0 OR GPL-2.0-or-later),
#             the 3.6 version lib60870's dependencies/README.md names.
set -e
ROOT="$(cd "$(dirname "$0")/.." && pwd)"
TP="$ROOT/third_party"
LIB60870_VER=2.4.1
LIB60870_SHA=d5708b9885c2c068ac9d9bae4696a624bd1d1d6645a1b1a9261c00274bc36c3a
MBEDTLS_VER=3.6.6
MBEDTLS_SHA=8fb65fae8dcae5840f793c0a334860a411f884cc537ea290ce1c52bb64ca007a
mkdir -p "$TP" && cd "$TP"

get() { # url file sha
  [ -f "$2" ] || curl -fsSL -o "$2" "$1"
  echo "$3  $2" | sha256sum -c - >/dev/null || { echo "checksum mismatch: $2" >&2; exit 1; }
}
get "https://codeload.github.com/mz-automation/lib60870/tar.gz/refs/tags/v$LIB60870_VER" lib60870-$LIB60870_VER.tar.gz $LIB60870_SHA
get "https://github.com/Mbed-TLS/mbedtls/releases/download/mbedtls-$MBEDTLS_VER/mbedtls-$MBEDTLS_VER.tar.bz2" mbedtls-$MBEDTLS_VER.tar.bz2 $MBEDTLS_SHA

SRC="$TP/lib60870-$LIB60870_VER"
if [ ! -f "$SRC/.qnx-patched" ]; then
  rm -rf "$SRC"
  tar xzf lib60870-$LIB60870_VER.tar.gz
  tar xjf mbedtls-$MBEDTLS_VER.tar.bz2 -C "$SRC/lib60870-C/dependencies"
  for p in "$ROOT"/patches/*.patch; do
    (cd "$SRC" && patch -p1 --quiet < "$p") && echo "applied $(basename "$p")"
  done
  touch "$SRC/.qnx-patched"
fi
echo "lib60870 $LIB60870_VER + Mbed TLS $MBEDTLS_VER ready in $SRC"
