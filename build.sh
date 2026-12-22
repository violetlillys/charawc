#!/bin/sh
# Build the charaWC stack into ./prefix.
#
#   ./build.sh          incremental
#   ./build.sh clean    wipe the build directories first
#   PNG=0 ./build.sh    no libspng; wallpapers fall back to a solid colour

set -e

case ${1:-} in
	''|clean) ;;
	-h|--help)
		awk 'NR>1 && /^#/ {sub(/^# ?/, ""); print} NR>1 && !/^#/ {exit}' "$0"
		exit 0
		;;
	*)
		echo "error: unknown argument '$1' (expected: clean, -h, --help)" >&2
		exit 1
		;;
esac

ROOT=$(cd "$(dirname "$0")" && pwd)
PREFIX="$ROOT/prefix"
SRC="$ROOT/src"
PNG=${PNG:-1}

# Keep the caller's search path so that "is spng already installed?" asks about
# the system rather than about a copy an earlier run left in ./prefix.
SYSTEM_PKG_CONFIG_PATH=${PKG_CONFIG_PATH:-}
export PKG_CONFIG_PATH="$PREFIX/lib/pkgconfig${SYSTEM_PKG_CONFIG_PATH:+:$SYSTEM_PKG_CONFIG_PATH}"
if [ -n "${PKG_CONFIG_PATH_FOR_TARGET:-}" ]; then
	export PKG_CONFIG_PATH_FOR_TARGET="$PREFIX/lib/pkgconfig:$PKG_CONFIG_PATH_FOR_TARGET"
fi

# libspng is bundled only as a fallback: skip it entirely without PNG support,
# and prefer a distribution package when there is one.
SPNG=bundled
if [ "$PNG" = 0 ]; then
	SPNG=disabled
elif PKG_CONFIG_PATH=$SYSTEM_PKG_CONFIG_PATH pkg-config --exists spng 2>/dev/null; then
	SPNG=system
fi

REQUIRED="neuswc neuwld"
[ "$SPNG" = bundled ] && REQUIRED="libspng $REQUIRED"

for sub in $REQUIRED; do
	[ -e "$SRC/$sub/meson.build" ] && continue
	echo "error: src/$sub is empty -- the subprojects are git submodules." >&2
	echo "       run: git submodule update --init --recursive" >&2
	exit 1
done

for f in "$SRC/neuswc/protocol/wlr-layer-shell-unstable-v1.xml" \
         "$SRC/neuswc/protocol/wlr-foreign-toplevel-management-unstable-v1.xml"; do
	[ -e "$f" ] || { echo "error: missing required protocol XML: $f" >&2; exit 1; }
done

WLPROTO=$(pkg-config --variable=pkgdatadir wayland-protocols 2>/dev/null) || {
	echo "error: pkg-config failed to locate wayland-protocols" >&2
	exit 1
}
[ -n "$WLPROTO" ] || { echo "error: wayland-protocols pkgdatadir is empty" >&2; exit 1; }
[ -e "$WLPROTO/staging/ext-workspace/ext-workspace-v1.xml" ] || {
	echo "error: $WLPROTO lacks staging/ext-workspace/ext-workspace-v1.xml; install a newer wayland-protocols (e.g. 1.49)" >&2
	exit 1
}

[ "$1" = clean ] && rm -rf "$SRC"/neuwld/build "$SRC"/libspng/build \
	"$SRC"/neuswc/build "$SRC"/charabar/build

# Clear stale bundled libspng artifacts when switching between bundled, system,
# and PNG=0 modes, since $PREFIX/lib/pkgconfig precedes system search paths.
mkdir -p "$PREFIX"
if [ ! -f "$PREFIX/.spng-mode" ] || [ "$(cat "$PREFIX/.spng-mode")" != "$SPNG" ]; then
	rm -f "$PREFIX/lib/pkgconfig/spng.pc" "$PREFIX"/lib/libspng.* \
	      "$PREFIX/include/spng.h"
	printf '%s\n' "$SPNG" >"$PREFIX/.spng-mode"
fi

step() { printf '\n==> %s\n' "$1"; }

meson_configure() {
	# Keep libraries and pkg-config files in the paths used by the build,
	# runtime linker and installer, including on multiarch distributions.
	if [ -d build ]; then
		meson setup --reconfigure build --prefix="$PREFIX" --libdir=lib --buildtype=release "$@"
	else
		meson setup build --prefix="$PREFIX" --libdir=lib --buildtype=release "$@"
	fi
}

case $SPNG in
system)   printf '\n==> libspng: using the version installed on this system\n' ;;
disabled) printf '\n==> libspng: skipped (PNG=0, wallpaper images unavailable)\n' ;;
bundled)
	step libspng
	cd "$SRC/libspng"
	meson_configure
	meson install -C build
	;;
esac

step neuwld
cd "$SRC/neuwld"
# GPU composition is required here, not an optional auto-detected extra:
# fail the build on missing dependencies instead of silently dropping GBM.
# Older compilers expose their C23 support under the draft standard name.
meson_configure -Ddrm=enabled -Ddrivers=auto,gbm -Dc_std=c23,c2x
meson install -C build

step neuswc
cd "$SRC/neuswc"
meson_configure
meson install -C build

step charawc
cd "$SRC/charawc"
pkg-config --exists swc || {
	echo "error: pkg-config cannot find swc after installing neuswc" >&2
	exit 1
}
# $ORIGIN/lib comes first so that install.sh can put libswc beside the
# installed binary and the session stops depending on this checkout staying
# where it is. Nothing sits there in the build tree, so it falls through.
make PNG="$PNG" EXTRA_CPPFLAGS="-I$PREFIX/include" \
     EXTRA_LDFLAGS="-Wl,-rpath,'\$\$ORIGIN/lib' -Wl,-rpath,$PREFIX/lib"

step charabar
cd "$SRC/charabar"
make

printf '\nbuilt:\n'
printf '  %s\n' "$SRC/charawc/charawc" "$SRC/charawc/charactl" \
	"$SRC/charabar/charabar" "$SRC/neuswc/build/launch/swc-launch"
printf '\nswc-launch must be installed setuid root to start a session:\n'
printf '  sudo install -m 4755 -o root -g root \\\n'
printf '    %s /usr/local/bin/swc-launch\n' "$SRC/neuswc/build/launch/swc-launch"
printf '\nthen: ./install.sh\n'
