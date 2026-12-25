#!/bin/sh
# Run SynCE's dccm on macOS without udev or a system D-Bus.
#   macos/synce-mac.sh start [device_ip] [local_ip]   (defaults 169.254.2.1 169.254.2.2)
#   macos/synce-mac.sh stop
#   macos/synce-mac.sh env    -> prints the export line for the synce-* tools
set -e
TOP=$(cd "$(dirname "$0")/.." && pwd)
RUN="$TOP/_run"
PREFIX="$TOP/_install"
SOCK="$RUN/system_bus_socket"
# D-Bus addresses need everything but these characters percent-encoded.
ADDR="unix:path=$(printf %s "$SOCK" | perl -pe 's{([^-0-9A-Za-z_/.])}{sprintf "%%%02x", ord $1}ge')"

# Quote a string for the shell.
quote() { printf "'%s'" "$(printf %s "$1" | sed "s/'/'\\\\''/g")"; }

# stop_one NAME PROGRAM: stop the process in NAME.pid, but only if it still is
# PROGRAM. After a crash or reboot the pid may belong to something else.
stop_one() {
  [ -f "$RUN/$1.pid" ] || return 0
  pid=$(cat "$RUN/$1.pid")
  if [ -n "$pid" ]; then
    comm=$(ps -p "$pid" -o comm= 2>/dev/null || true)
    if [ "${comm##*/}" = "$2" ]; then kill "$pid" 2>/dev/null || true; fi
  fi
  rm -f "$RUN/$1.pid"
}

case "${1:-start}" in
  env)
    echo "export DBUS_SYSTEM_BUS_ADDRESS=$(quote "$ADDR") PATH=$(quote "$PREFIX/bin"):\"\$PATH\""
    ;;
  stop)
    stop_one dccm dccm
    stop_one dbus dbus-daemon
    rm -f "$SOCK"
    echo "stopped"
    ;;
  start)
    DEV_IP=${2:-169.254.2.1}; LOCAL_IP=${3:-169.254.2.2}
    IFACE=$(ifconfig | awk -v ip="$LOCAL_IP" '/^[a-z]/{i=$1} $1=="inet" && $2==ip {sub(":","",i); print i}')
    if [ -z "$IFACE" ]; then
      if [ "$LOCAL_IP" = 192.168.131.102 ]; then
        # USB-serial: register now; dccm waits until pppd brings ppp0 up.
        IFACE=ppp0
        echo "ppp0 not up yet; dccm will wait for it (start macos/synce-serial.sh)"
      else
        echo "no interface has $LOCAL_IP; is the RNDIS link up?" >&2; exit 1
      fi
    fi
    # On a PPP link (USB serial mode, macos/synce-serial.sh) the device
    # connects by itself; only RNDIS needs dccm to wake it up.
    case "$IFACE" in ppp*) RNDIS=false ;; *) RNDIS=true ;; esac
    mkdir -p "$RUN" "$PREFIX/var/run"
    cat > "$RUN/dbus.conf" <<CONF
<!DOCTYPE busconfig PUBLIC "-//freedesktop//DTD D-BUS Bus Configuration 1.0//EN"
 "http://www.freedesktop.org/standards/dbus/1.0/busconfig.dtd">
<busconfig>
  <type>system</type>
  <listen>$ADDR</listen>
  <auth>EXTERNAL</auth>
  <policy user="$(id -un)">
    <allow own="*"/>
    <allow send_destination="*"/>
    <allow receive_sender="*"/>
  </policy>
  <policy context="default">
    <deny own="*"/>
    <deny send_destination="*"/>
    <allow send_destination="org.freedesktop.DBus"/>
  </policy>
</busconfig>
CONF
    "$0" stop >/dev/null
    dbus-daemon --config-file="$RUN/dbus.conf" --fork --print-pid > "$RUN/dbus.pid"
    export DBUS_SYSTEM_BUS_ADDRESS="$ADDR"
    "$PREFIX/libexec/dccm" -f -l 6 > "$RUN/dccm.log" 2>&1 &
    echo $! > "$RUN/dccm.pid"
    i=0
    until dbus-send --system --print-reply --dest=org.freedesktop.DBus / org.freedesktop.DBus.NameHasOwner string:org.synce.dccm 2>/dev/null | grep -q "boolean true"; do
      i=$((i+1)); [ $i -gt 50 ] && { echo "dccm did not register on the bus; see $RUN/dccm.log" >&2; exit 1; }
      sleep 0.2
    done
    dbus-send --system --print-reply --dest=org.synce.dccm /org/synce/dccm/DeviceManagerControl \
      org.synce.dccm.DeviceManager.Control.DeviceConnected \
      string:"/macos/$IFACE" string:"$DEV_IP" string:"$LOCAL_IP" boolean:$RNDIS >/dev/null
    echo "dccm pid $(cat "$RUN/dccm.pid"), device $DEV_IP via $IFACE ($LOCAL_IP); log: $RUN/dccm.log"
    ;;
esac
