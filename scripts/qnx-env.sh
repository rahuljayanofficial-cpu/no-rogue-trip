# Source this from Git Bash on a Windows host to use the QNX SDP 8.0 toolchain.
# On a Linux host, source the SDP's own qnxsdp-env.sh instead.
# Set QNX_SDP to your SDP install folder first (default: ~/qnx800).
: "${QNX_SDP:=$HOME/qnx800}"
export QNX_TARGET="$QNX_SDP/target/qnx"
export QNX_HOST="$QNX_SDP/host/win64/x86_64"
export QNX_CONFIGURATION_EXCLUSIVE="${QNX_CONFIGURATION_EXCLUSIVE:-$USERPROFILE/.qnx}"
export QNX_CONFIGURATION="$QNX_CONFIGURATION_EXCLUSIVE"
export PATH="$(cygpath -u "$QNX_HOST")/usr/bin:$(cygpath -u "$QNX_SDP")/host/common/bin:$PATH"
