#!/bin/sh
# Copies breakerd, the outstation, viewd and the outstation's TLS files to a QNX
# target over ssh, and starts them (viewd as uid 1004, serving port 4270): breakerd as root (it drops to uid 1002 once its
# paths are attached), the outstation as root (it drops to uid 1001 once its
# TLS key is loaded, before it opens the breakers).
# Env: CERTS (from scripts/make-certs.sh), QNX_TARGET_HOST, QNX_TARGET_PORT,
#      QNX_TARGET_KEY, QNX_KNOWN_HOSTS, QNX_ARCH.
set -eu
ROOT=$(cd "$(dirname "$0")/.." && pwd)
CERTS=${CERTS:?set CERTS to the directory made by scripts/make-certs.sh}
H=${QNX_TARGET_HOST:-127.0.0.1}
P=${QNX_TARGET_PORT:-22}
OUT="$ROOT/out/qnx-${QNX_ARCH:-x86_64}"
D=/tmp/norogue
O="-o StrictHostKeyChecking=no -o UserKnownHostsFile=${QNX_KNOWN_HOSTS:-/dev/null} -o BatchMode=yes"
[ -n "${QNX_TARGET_KEY:-}" ] && O="$O -i $QNX_TARGET_KEY"

ssh $O -p "$P" root@"$H" "slay -9 viewd outstation breakerd >/dev/null 2>&1; rm -rf $D; mkdir -p $D/certs"
scp -O $O -P "$P" "$OUT/breakerd" "$OUT/outstation" "$OUT/viewd" root@"$H":$D/
scp -O $O -P "$P" "$CERTS/outstation.key" "$CERTS/outstation.crt" "$CERTS/ca.crt" "$CERTS/control-centre.crt" root@"$H":$D/certs/
ssh $O -p "$P" root@"$H" "cd $D && chmod 600 certs/outstation.key && chmod 755 breakerd outstation viewd &&
  ./breakerd -u 1002 -w 1001 >breakerd.log 2>&1 </dev/null &
  sleep 1; cd $D && ./outstation -d certs -u 1001 >outstation.log 2>&1 </dev/null &
  sleep 2; cd $D && ./viewd -u 1004 -o $D/outstation.log -b $D/breakerd.log >viewd.log 2>&1 </dev/null &
  sleep 1; cat $D/breakerd.log $D/outstation.log $D/viewd.log; ls -l /dev/breaker; pidin -f aenu | grep -E 'breakerd|outstation|viewd' | grep -v grep"
