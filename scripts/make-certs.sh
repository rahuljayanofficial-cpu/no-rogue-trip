#!/bin/sh
# Makes the demo certificates (RSA-2048, SHA-256) in <outdir>:
#   ca              the substation CA
#   outstation      the outstation's own certificate
#   control-centre  the one client certificate the outstation accepts
#   intruder        issued by the same CA, but not on the outstation's list
#   rogue           same names as the control centre, issued by another CA
# Usage: scripts/make-certs.sh <outdir>      (keep <outdir> out of git)
set -eu
OUT=${1:?usage: make-certs.sh <outdir>}
mkdir -p "$OUT"
cd "$OUT"
export MSYS_NO_PATHCONV=1 # Git Bash on Windows: keep "/O=..." as it is

key() { openssl genpkey -algorithm RSA -pkeyopt rsa_keygen_bits:2048 -out "$1.key" 2>/dev/null; }
ca() {
  key "$1"
  openssl req -x509 -new -key "$1.key" -sha256 -days 3650 -subj "/O=No Rogue Trip demo/CN=$2" \
    -addext "basicConstraints=critical,CA:TRUE" -addext "keyUsage=critical,keyCertSign,cRLSign" -out "$1.crt"
}
leaf() { # name, common name, issuing CA, extended key usage
  key "$1"
  openssl req -new -key "$1.key" -subj "/O=No Rogue Trip demo/CN=$2" -out "$1.csr"
  printf 'basicConstraints=critical,CA:FALSE\nkeyUsage=critical,digitalSignature,keyEncipherment\nextendedKeyUsage=%s\n' "$4" >"$1.ext"
  openssl x509 -req -in "$1.csr" -CA "$3.crt" -CAkey "$3.key" -CAcreateserial -sha256 -days 825 -extfile "$1.ext" -out "$1.crt" 2>/dev/null
  rm -f "$1.csr" "$1.ext"
}
ca ca "Substation CA"
ca rogue-ca "Substation CA"
leaf outstation "outstation bay 1" ca serverAuth
leaf control-centre "control centre" ca clientAuth
leaf intruder "control centre 2" ca clientAuth
leaf rogue "control centre" rogue-ca clientAuth
rm -f ./*.srl
chmod 600 ./*.key
ls
