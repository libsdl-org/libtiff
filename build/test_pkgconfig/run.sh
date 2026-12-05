#!/bin/sh
# Downstream test: build a program against an installed libtiff using only
# its pkg-config file (libtiff-4.pc), as a non-CMake project would, and run
# it.  The program is test_codecs.c from test_cmake_codecs, which
# round-trips an image through every codec the library was built with, so
# a static libtiff pulls in every codec dependency.
#
# Usage: sh run.sh <install prefix> <mode> <build directory>
#
#   shared       pkg-config --libs: link the shared libtiff.
#   static       pkg-config --static --libs: link a static libtiff, with
#                the dependencies as installed (shared or static).
#   full-static  As static, and link with -static, so that every library
#                must be a static archive and must be named, directly or
#                through Requires.private, by libtiff-4.pc.  This catches
#                any dependency that the pkg-config file leaves out.  It
#                needs a platform with static system libraries, such as
#                Linux with glibc.
#
# PKG_CONFIG and CC select the tools (default pkg-config and cc).  Without
# pkg-config the test is skipped, except in full-static mode.

set -e

if [ $# -ne 3 ]; then
    echo "Usage: $0 <install prefix> shared|static|full-static <build directory>" >&2
    exit 2
fi
prefix=$1
mode=$2
builddir=$3
srcdir=$(cd "$(dirname "$0")" && pwd)
PKG_CONFIG=${PKG_CONFIG:-pkg-config}
CC=${CC:-cc}

case $mode in
    shared) pc_opts="" ; ld_opts="" ;;
    static) pc_opts="--static" ; ld_opts="" ;;
    full-static) pc_opts="--static" ; ld_opts="-static" ;;
    *) echo "$0: unknown mode: $mode" >&2 ; exit 2 ;;
esac

if ! command -v "$PKG_CONFIG" >/dev/null 2>&1; then
    if [ "$mode" = full-static ]; then
        echo "$0: $PKG_CONFIG not found" >&2
        exit 1
    fi
    echo "pkg-config consumer test skipped: $PKG_CONFIG not found"
    exit 0
fi

# Find libtiff-4.pc under the prefix (lib, lib64 or a multiarch libdir).
pcdir=
for d in "$prefix"/lib*/pkgconfig "$prefix"/lib/*/pkgconfig; do
    if [ -f "$d/libtiff-4.pc" ]; then
        pcdir=$d
        break
    fi
done
if [ -z "$pcdir" ]; then
    echo "$0: libtiff-4.pc not found under $prefix" >&2
    exit 1
fi
PKG_CONFIG_PATH="$pcdir${PKG_CONFIG_PATH:+:$PKG_CONFIG_PATH}"
export PKG_CONFIG_PATH

cflags=$("$PKG_CONFIG" --cflags libtiff-4)
libs=$("$PKG_CONFIG" $pc_opts --libs libtiff-4)
if [ "$mode" = full-static ] &&
    "$PKG_CONFIG" --print-requires-private libtiff-4 | grep -q '^Lerc' &&
    ! "$PKG_CONFIG" --atleast-version=4.1 Lerc; then
    # libLerc is C++.  Before LERC 4.1, Lerc.pc does not name the C++
    # runtime in Libs.private, so a C program cannot link the static
    # library from pkg-config alone (Ubuntu 26.04 ships LERC 4.0).  That
    # is a gap in Lerc.pc, not in libtiff-4.pc; add the runtime here.
    echo "Lerc $("$PKG_CONFIG" --modversion Lerc) predates LERC 4.1: adding -lstdc++ -lm"
    libs="$libs -lstdc++ -lm"
fi
if [ "$mode" = shared ]; then
    # Find the shared libtiff at run time without installing it.
    libdir=$("$PKG_CONFIG" --variable=libdir libtiff-4)
    ld_opts="-Wl,-rpath,$libdir"
fi

mkdir -p "$builddir"
cd "$builddir"
echo "$CC $cflags -o test_codecs $srcdir/../test_cmake_codecs/test_codecs.c $ld_opts $libs"
# $cflags, $ld_opts and $libs are deliberately split into words.
# shellcheck disable=SC2086
"$CC" $cflags -o test_codecs "$srcdir/../test_cmake_codecs/test_codecs.c" \
    $ld_opts $libs
./test_codecs
