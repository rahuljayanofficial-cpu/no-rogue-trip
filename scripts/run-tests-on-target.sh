#!/bin/sh
# Copies lib60870's upstream test runner and its certificate files to a QNX 8.0 target
# over ssh and runs it there. Output is captured on this host (pty keeps it line-buffered).
# Env: QNX_TARGET_HOST (default 127.0.0.1), QNX_TARGET_PORT (default 22), QNX_TARGET_KEY (ssh key), QNX_ARCH.
set -e
ROOT="$(cd "$(dirname "$0")/.." && pwd)"
L="$ROOT/third_party/lib60870-2.4.1/lib60870-C"
A=${QNX_ARCH:-x86_64}
if [ "${MBEDTLS:-2}" = 2 ]; then B=build-qnx-$A-mbedtls2; else B=build-qnx-$A; fi
B=${BUILD_DIR:-$B}
H="${QNX_TARGET_HOST:-127.0.0.1}"; P="${QNX_TARGET_PORT:-22}"
O="-o StrictHostKeyChecking=no -o UserKnownHostsFile=${QNX_KNOWN_HOSTS:-/dev/null} -o BatchMode=yes ${QNX_TARGET_KEY:+-i $QNX_TARGET_KEY}"
D=/tmp/lib60870-tests
ssh $O -p "$P" root@"$H" "rm -rf $D; mkdir -p $D"
scp -O -q $O -P "$P" "$L/$B/tests.exe" "$L"/tests/*.pem "$L"/tests/*.cer "$L"/tests/certs/* root@"$H":$D/
ssh -tt $O -p "$P" root@"$H" "cd $D && uname -a && ./tests.exe; echo TESTS_EXIT=\$?"
