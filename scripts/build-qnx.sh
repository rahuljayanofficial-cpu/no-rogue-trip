#!/bin/sh
# Builds lib60870 (with Mbed TLS) and its upstream test runner for QNX 8.0.
# Needs: scripts/fetch-upstream.sh run first; QNX_SDP set (see scripts/qnx-env.sh).
set -e
ROOT="$(cd "$(dirname "$0")/.." && pwd)"
. "$ROOT/scripts/qnx-env.sh"
L="$ROOT/third_party/lib60870-2.4.1/lib60870-C"
A="${QNX_ARCH:-x86_64}"
# MBEDTLS=2 (default): Mbed TLS 2.28.10 with upstream's ssl_srv.c patch; MBEDTLS=3: Mbed TLS 3.6.6
if [ "${MBEDTLS:-2}" = 2 ]; then
  B="build-qnx-$A-mbedtls2"; TLS="WITH_MBEDTLS=1 MBEDTLS_DIR=dependencies/mbedtls-2.28.10"
else
  B="build-qnx-$A"; TLS="WITH_MBEDTLS3=1 MBEDTLS_DIR=dependencies/mbedtls-3.6.6"
fi
make -C "$L" TARGET=QNX QNX_ARCH="$A" $TLS LIB_OBJS_DIR="$B" -j4 lib tests
ls -l "$L/$B/liblib60870.a" "$L/$B/tests.exe"
