#!/bin/sh
# Build synce-core on macOS (Homebrew) and install it into ./_install.
#
#   macos/build.sh                 bootstrap (if needed), configure, make, make install
#   macos/build.sh --reconfigure   force bootstrap + configure again
#   macos/build.sh --clean         remove build/ and _install/ first
#   Extra arguments after "--" are passed to configure.
#
# Needs: brew install autoconf automake libtool pkg-config glib dbus libusb
set -e
TOP=$(cd "$(dirname "$0")/.." && pwd)
BUILD="$TOP/build"
PREFIX="$TOP/_install"
BREW=$(brew --prefix 2>/dev/null || echo /opt/homebrew)

reconfigure=no
while [ $# -gt 0 ]; do
  case "$1" in
    --reconfigure) reconfigure=yes ;;
    --clean) rm -rf "$BUILD" "$PREFIX"; reconfigure=yes ;;
    --) shift; break ;;
    *) echo "unknown option: $1" >&2; exit 2 ;;
  esac
  shift
done

# bootstrap calls "libtoolize"; Homebrew only installs it as glibtoolize
# unless its gnubin directory is on PATH.
export PATH="$BREW/opt/libtool/libexec/gnubin:$PATH"

cd "$TOP"
if [ "$reconfigure" = yes ] || [ ! -x configure ]; then
  sh ./bootstrap
fi

mkdir -p "$BUILD"
cd "$BUILD"
if [ "$reconfigure" = yes ] || [ ! -f Makefile ]; then
  # -std=gnu17: the code predates C23, where "f()" means "f(void)".
  # DHCLIENTPATH: only used by the Linux udev scripts; not needed on macOS.
  # Python bindings need Pyrex, which is long gone.
  ../configure \
    --prefix="$PREFIX" \
    --disable-python-bindings \
    --enable-dccm-file-support \
    DHCLIENTPATH=/usr/bin/true \
    CFLAGS="${CFLAGS:--g -O2} -std=gnu17" \
    "$@"
fi

make -j"$(sysctl -n hw.ncpu)"
make install

# dccm hands each client connection over through a unix socket here.
mkdir -p "$PREFIX/var/run"

# USB-serial (non-RNDIS) devices: libusb bridge for pppd (macos/synce-serial.sh).
if pkg-config --exists libusb-1.0; then
  cc -O2 -Wall -o "$PREFIX/bin/usbserial-bridge" "$TOP/macos/usbserial-bridge.c" \
    $(pkg-config --cflags --libs libusb-1.0) -lpthread
else
  echo "libusb-1.0 not found: skipping usbserial-bridge (brew install libusb)" >&2
fi

echo
echo "Installed into $PREFIX"
echo "Run: macos/synce-mac.sh start   then   eval \"\$(macos/synce-mac.sh env)\""
