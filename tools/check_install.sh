#!/bin/sh
set -eu

# `make install` into a temporary DESTDIR, then builds examples/embed_tcp.c against the installed
# files with `pkg-config --cflags --libs mogbus`, once against the shared and once against the
# static library, runs both, and checks that `make uninstall` leaves no file behind.
# Run by `make lib-check` (MAKE and CC come from the Makefile); skipped without pkg-config.

root=$(cd "$(dirname "$0")/.." && pwd)
make=${MAKE:-make}
cc=${CC:-cc}
prefix=/opt/mogbus-check
case $(uname -s) in
Darwin) shlib=libmogbus.dylib ;;
*) shlib=libmogbus.so ;;
esac

command -v pkg-config >/dev/null 2>&1 || { echo "check_install: skipped (no pkg-config)"; exit 0; }

work=$(mktemp -d)
trap 'rm -rf "$work"' EXIT INT TERM
dest=$work/root
root_prefix=$dest$prefix

cd "$root"
$make --no-print-directory install DESTDIR="$dest" PREFIX="$prefix" >"$work/install.log" 2>&1 ||
	{ cat "$work/install.log" >&2; echo "check_install: make install failed" >&2; exit 1; }

for f in lib/libmogbus.a lib/$shlib lib/pkgconfig/mogbus.pc include/mogbus.h \
	share/doc/mogbus/README.md share/doc/mogbus/docs/building.md; do
	[ -f "$root_prefix/$f" ] || { echo "check_install: $f was not installed" >&2; exit 1; }
done
if [ -f "$root_prefix/bin/mogbus" ]; then
	"$root_prefix/bin/mogbus" --version >/dev/null
	"$root_prefix/bin/mogbus" --check "$root_prefix/share/mogbus/profiles/minimal.scm"
fi

# The installed mogbus.pc names the final prefix; a copy with the prefix moved into the temporary
# DESTDIR makes its -I and -L paths real. (PKG_CONFIG_SYSROOT_DIR would also rewrite the -L of
# OpenSSL's Libs, which live outside the DESTDIR, for example under Homebrew.)
mkdir "$work/pc"
sed -e "s|^prefix=.*|prefix=$root_prefix|" -e "s|^libdir=.*|libdir=$root_prefix/lib|" -e "s|^includedir=.*|includedir=$root_prefix/include|" "$root_prefix/lib/pkgconfig/mogbus.pc" > "$work/pc/mogbus.pc"
export PKG_CONFIG_PATH=$work/pc${PKG_CONFIG_PATH:+:$PKG_CONFIG_PATH}
header_version=$(awk '/^#define MOGBUS_VERSION_(MAJOR|MINOR|PATCH)/ { v = v (v ? "." : "") $3 } END { print v }' include/mogbus.h)
[ "$(pkg-config --modversion mogbus)" = "$header_version" ] ||
	{ echo "check_install: mogbus.pc has version $(pkg-config --modversion mogbus), not $header_version" >&2; exit 1; }
cflags=$(pkg-config --cflags mogbus)

# Shared: the library is found at run time through LD_LIBRARY_PATH (macOS: an rpath, the dylib's
# install_name is @rpath/libmogbus.dylib).
rpath=
[ "$shlib" = libmogbus.dylib ] && rpath="-Wl,-rpath,$root_prefix/lib"
# shellcheck disable=SC2086
$cc $cflags examples/embed_tcp.c $(pkg-config --libs mogbus) $rpath -o "$work/embed_shared"
LD_LIBRARY_PATH=$root_prefix/lib "$work/embed_shared" >/dev/null

# Static: --static adds Libs.private (and the OpenSSL requirement of a TLS build). Linux and the
# BSDs pin libmogbus with -Bstatic; macOS has no such switch (and no fully static executables), so
# there libmogbus.a is named by path and the system libraries still link dynamically.
if [ "$shlib" = libmogbus.dylib ]; then
	static_libs=$(pkg-config --static --libs mogbus | sed "s|-lmogbus|$root_prefix/lib/libmogbus.a|")
else
	static_libs=$(pkg-config --static --libs mogbus | sed 's/-lmogbus/-Wl,-Bstatic -lmogbus -Wl,-Bdynamic/')
fi
# shellcheck disable=SC2086
$cc $cflags examples/embed_tcp.c $static_libs -o "$work/embed_static"
"$work/embed_static" >/dev/null

$make --no-print-directory uninstall DESTDIR="$dest" PREFIX="$prefix" >"$work/uninstall.log" 2>&1 ||
	{ cat "$work/uninstall.log" >&2; echo "check_install: make uninstall failed" >&2; exit 1; }
left=$(find "$dest" -type f)
[ -z "$left" ] || { echo "check_install: make uninstall left files behind:" >&2; echo "$left" >&2; exit 1; }
echo "check_install: ok"
