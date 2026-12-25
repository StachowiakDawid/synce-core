#!/bin/sh
# Bring up the PPP link to a Windows CE device in "USB serial" ActiveSync
# mode (Microsoft 045e:00ce; no RNDIS), using usbserial-bridge + pppd.
#
#   sudo macos/synce-serial.sh [vid pid]     runs in the foreground; Ctrl-C stops
#   sudo DUMP=2048 macos/synce-serial.sh     also hex-dumps the first bytes each way
#
# Then, as yourself:  macos/synce-mac.sh start 192.168.131.201 192.168.131.102
#
# pppd needs root to create the ppp interface. The addresses are the ones
# SynCE's synce-serial used on Linux.
set -e
TOP=$(cd "$(dirname "$0")/.." && pwd)
BRIDGE="$TOP/_install/bin/usbserial-bridge"
LOCAL_IP=192.168.131.102
DEV_IP=192.168.131.201
VID=${1:-045e}
PID=${2:-00ce}

[ "$(id -u)" = 0 ] || { echo "run with sudo" >&2; exit 1; }
[ -x "$BRIDGE" ] || { echo "build $BRIDGE first (macos/build.sh)" >&2; exit 1; }
# Apple's pppd refuses to start without a system options file.
[ -f /etc/ppp/options ] || { mkdir -p /etc/ppp; : > /etc/ppp/options; }

mkdir -p "$TOP/_run"
LOG="$TOP/_run/ppp.log"
: > "$LOG"
chown "${SUDO_UID:-0}:${SUDO_GID:-0}" "$LOG" 2>/dev/null || true
echo "PPP log: $LOG"

# pppd runs the "pty" command through sh, so quote the path for it.
BRIDGE_Q="'$(printf %s "$BRIDGE" | sed "s/'/'\\\\''/g")'"

exec /usr/sbin/pppd pty "$BRIDGE_Q -v $VID -p $PID -d ${DUMP:-0} pty" \
  nodetach noauth local nocrtscts \
  "$LOCAL_IP:$DEV_IP" ms-dns "$LOCAL_IP" \
  nodefaultroute noproxyarp \
  novj noccp \
  lcp-echo-interval 0 \
  debug logfile "$LOG"
