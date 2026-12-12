dnl                                               -*- Autoconf -*-
dnl Tag Image File Format (TIFF) Software
dnl
dnl Copyright (C) 2004, Andrey Kiselev <dron@ak4719.spb.edu>
dnl
dnl Permission to use, copy, modify, distribute, and sell this software and 
dnl its documentation for any purpose is hereby granted without fee, provided
dnl that (i) the above copyright notices and this permission notice appear in
dnl all copies of the software and related documentation, and (ii) the names of
dnl Sam Leffler and Silicon Graphics may not be used in any advertising or
dnl publicity relating to the software without the specific, prior written
dnl permission of Sam Leffler and Silicon Graphics.
dnl 
dnl THE SOFTWARE IS PROVIDED "AS-IS" AND WITHOUT WARRANTY OF ANY KIND, 
dnl EXPRESS, IMPLIED OR OTHERWISE, INCLUDING WITHOUT LIMITATION, ANY 
dnl WARRANTY OF MERCHANTABILITY OR FITNESS FOR A PARTICULAR PURPOSE.  
dnl 
dnl IN NO EVENT SHALL SAM LEFFLER OR SILICON GRAPHICS BE LIABLE FOR
dnl ANY SPECIAL, INCIDENTAL, INDIRECT OR CONSEQUENTIAL DAMAGES OF ANY KIND,
dnl OR ANY DAMAGES WHATSOEVER RESULTING FROM LOSS OF USE, DATA OR PROFITS,
dnl WHETHER OR NOT ADVISED OF THE POSSIBILITY OF DAMAGE, AND ON ANY THEORY OF 
dnl LIABILITY, ARISING OUT OF OR IN CONNECTION WITH THE USE OR PERFORMANCE 
dnl OF THIS SOFTWARE.

dnl Process this file with autoconf to produce a configure script.

AC_PREREQ([2.71])
AC_INIT([LibTIFF Software],[4.7.2],[tiff@lists.osgeo.org],[tiff])
AC_CONFIG_AUX_DIR(config)
AC_CONFIG_MACRO_DIR(m4)
AC_LANG(C)

dnl Compute the canonical host (run-time) system type variable
AC_CANONICAL_HOST

AM_INIT_AUTOMAKE([dist-xz tar-ustar])
dnl Do not rebuild generated files every time
AM_MAINTAINER_MODE

dnl Versioning.
dnl Don't fill the ALPHA_VERSION field, if not applicable.
LIBTIFF_MAJOR_VERSION=4
LIBTIFF_MINOR_VERSION=7
LIBTIFF_MICRO_VERSION=2
LIBTIFF_ALPHA_VERSION=
LIBTIFF_VERSION=$LIBTIFF_MAJOR_VERSION.$LIBTIFF_MINOR_VERSION.$LIBTIFF_MICRO_VERSION$LIBTIFF_ALPHA_VERSION
dnl This (LIBTIFF_RELEASE_DATE) is used to set the #define TIFFLIB_VERSION in tiffvers.h.
LIBTIFF_RELEASE_DATE=$(cat ${srcdir}/RELEASE-DATE)


dnl Libtool library revision control info
dnl See the libtool documentation under the heading "Libtool's versioning
dnl system" in order to understand the meaning of these fields
dnl
dnl current
dnl      The most recent interface number that this library implements.
dnl revision
dnl      The implementation number of the current interface.
dnl age
dnl      The difference between the newest and oldest interfaces that
dnl      this library implements. In other words, the library implements
dnl      all the interface numbers in the range from number current -
dnl      age to current.
dnl
dnl Here are a set of rules to help you update your library version
dnl information:
dnl
dnl  1. Start with version information of `0:0:0' for each libtool library.
dnl  2. Update the version information only immediately before a public
dnl     release of your software. More frequent updates are unnecessary, and
dnl     only guarantee that the current interface number gets larger faster.
dnl  3. If the library source code has changed at all since the last update,
dnl     then increment revision (`c:r:a' becomes `c:r+1:a').
dnl  4. If any interfaces have been added, removed, or changed since the last
dnl     update, increment current, and set revision to 0.
dnl  5. If any interfaces have been added since the last public release, then
dnl     increment age.
dnl  6. If any interfaces have been removed since the last public release,
dnl     then set age to 0.                                
LIBTIFF_CURRENT=9
LIBTIFF_REVISION=0
LIBTIFF_AGE=3
LIBTIFF_VERSION_INFO=$LIBTIFF_CURRENT:$LIBTIFF_REVISION:$LIBTIFF_AGE

# This is a special hack for OpenBSD and MirOS systems. The dynamic linker
# in OpenBSD uses some special semantics for shared libraries. Their soname
# contains only two numbers, major and minor.
# See http://bugzilla.remotesensing.org/show_bug.cgi?id=838 for details.
#case "$host_os" in
#    openbsd* | mirbsd*)
#	LIBTIFF_VERSION_INFO=$LIBTIFF_MAJOR_VERSION$LIBTIFF_MINOR_VERSION:$LIBTIFF_MICRO_VERSION:0
#	;;
#    *)
#	LIBTIFF_VERSION_INFO=$LIBTIFF_MAJOR_VERSION:$LIBTIFF_MINOR_VERSION:$LIBTIFF_MICRO_VERSION
#	;;
#esac

AC_SUBST(LIBTIFF_MAJOR_VERSION)
AC_SUBST(LIBTIFF_MINOR_VERSION)
AC_SUBST(LIBTIFF_MICRO_VERSION)
AC_SUBST(LIBTIFF_ALPHA_VERSION)
AC_SUBST(LIBTIFF_VERSION)
AC_SUBST(LIBTIFF_VERSION_INFO)
AC_SUBST(LIBTIFF_RELEASE_DATE)

dnl Checks for programs.
AC_PROG_CC
AM_PROG_CC_C_O  # Necessary if objects are placed in subdirectories.

dnl Checks for programs
AC_PROG_INSTALL
AC_PROG_LN_S
# Used only for validating the source distribution during distcheck
AC_PATH_PROG(CMAKE, cmake)


# Check if LD supports linker scripts, and define automake conditional
# HAVE_LD_VERSION_SCRIPT if so.  This functionality is currently
# constrained to compilers using GNU ld on ELF systems or systems
# which provide an adequate emulation thereof.
AC_ARG_ENABLE([ld-version-script],
  AS_HELP_STRING([--disable-ld-version-script],
    [disable linker version script (default is enabled if supported)]),
    [have_ld_version_script=$enableval], [have_ld_version_script=yes])
#
# The test version script names a symbol which is not defined, as
# libtiff.map does on platforms without TIFFOpenW.  LLD 17 and later
# reject this unless --undefined-version is also given, so try with it
# if the version script does not work alone.  LD_VERSION_SCRIPT_FLAGS
# holds any extra flags needed.
LD_VERSION_SCRIPT_FLAGS=
if test "$have_ld_version_script" != no; then
  cat > conftest.map <<EOF
VERS_1 {
        global: sym;
};

VERS_2 {
        global: sym;
} VERS_1;
EOF
  save_LDFLAGS="$LDFLAGS"
  AC_MSG_CHECKING([if LD -Wl,--version-script works])
  LDFLAGS="$save_LDFLAGS -Wl,--version-script=conftest.map"
  AC_LINK_IFELSE([AC_LANG_PROGRAM([], [])],
                 [have_ld_version_script=yes], [have_ld_version_script=no])
  AC_MSG_RESULT($have_ld_version_script)
  if test "$have_ld_version_script" = no; then
    AC_MSG_CHECKING([if LD -Wl,--version-script works with -Wl,--undefined-version])
    LDFLAGS="$save_LDFLAGS -Wl,--undefined-version -Wl,--version-script=conftest.map"
    AC_LINK_IFELSE([AC_LANG_PROGRAM([], [])],
                   [have_ld_version_script=yes
                    LD_VERSION_SCRIPT_FLAGS=-Wl,--undefined-version],
                   [have_ld_version_script=no])
    AC_MSG_RESULT($have_ld_version_script)
  fi
  rm -f conftest.map
  LDFLAGS="$save_LDFLAGS"
fi
AC_SUBST([LD_VERSION_SCRIPT_FLAGS])
AM_CONDITIONAL(HAVE_LD_VERSION_SCRIPT, test "$have_ld_version_script" = "yes")


dnl Tests for Windows
AC_EXEEXT
AC_OBJEXT

dnl initialize libtool
LT_INIT([win32-dll])
LT_LANG([C++])

# Enable support for silent build rules
AM_SILENT_RULES

tiff_libs_private=
AC_SUBST(tiff_libs_private)

tiff_requires_private=
AC_SUBST(tiff_requires_private)


AM_CONDITIONAL(BUILD_STATIC, test "$enable_static" = "yes")

dnl Avoid -Werror to interfere with feature detection
SAVED_CFLAGS="$CFLAGS"
CFLAGS=$(echo "$CFLAGS " | sed "s/-Werror //")
SAVED_CXXFLAGS="$CXXFLAGS"
CXXFLAGS=$(echo "$CXXFLAGS " | sed "s/-Werror //")

dnl We don't need to add math library to all targets
case "${host_os}" in
    cygwin* | mingw32* | beos* | darwin*)
        ;;
    *)
	AC_CHECK_LIB(m,sin,[libm_lib=yes], [libm_lib=no],)
	if test "x$libm_lib" = "xyes" ; then
	  LIBS="-lm $LIBS"
	  tiff_libs_private="-lm ${tiff_libs_private}"
	fi
        ;;
esac

dnl Checks for header files.
AC_CHECK_HEADERS([assert.h fcntl.h io.h search.h unistd.h])

dnl Checks for typedefs, structures, and compiler characteristics.
AC_C_CONST
AC_C_BIGENDIAN
AC_TYPE_OFF_T
AC_TYPE_SIZE_T

AC_STRUCT_TM

dnl If the `fseeko' function is available, define `HAVE_FSEEKO'. Define
dnl `_LARGEFILE_SOURCE' if necessary.
AC_FUNC_FSEEKO

dnl Check if optarg (and presumably related externs) already declared in headers
AC_CHECK_DECLS([optarg])

dnl ---------------------------------------------------------------------------
dnl Deprecated features and backward compatibility
dnl ---------------------------------------------------------------------------

AC_ARG_ENABLE([deprecated],
  AS_HELP_STRING([--enable-deprecated],
      [enable deprecated features (default is disabled)]),
      [enable_deprecated=$enableval], [enable_deprecated=no])

if test "$enable_deprecated" = "yes"; then
  # Disable deprecated features to ensure clean build
  CPPFLAGS="-DTIFF_DISABLE_DEPRECATED $CPPFLAGS"
fi

dnl ---------------------------------------------------------------------------
dnl Optional counted_by annotations
dnl ---------------------------------------------------------------------------

AC_ARG_ENABLE([counted-by],
  AS_HELP_STRING([--enable-counted-by],
      [enable counted_by annotations; needs Clang support (default is disabled)]),
      [enable_counted_by=$enableval], [enable_counted_by=no])

if test "$enable_counted_by" = "yes"; then
  CFLAGS="$CFLAGS -fexperimental-late-parse-attributes"
  AC_MSG_CHECKING([for counted_by_or_null with -fexperimental-late-parse-attributes])
  AC_COMPILE_IFELSE([AC_LANG_PROGRAM(
      [[struct s { int *p __attribute__((counted_by_or_null(n))); int n; };]],
      [[struct s v = {0, 0}; return v.n;]])],
    [AC_MSG_RESULT([yes])],
    [AC_MSG_RESULT([no])
     AC_MSG_ERROR([--enable-counted-by requires a C compiler that supports -fexperimental-late-parse-attributes and the counted_by_or_null attribute (for example LLVM Clang 21 or AppleClang 17)])])
  CPPFLAGS="-DTIFF_ENABLE_COUNTED_BY $CPPFLAGS"
  # CFLAGS is restored from SAVED_CFLAGS at the end; keep the flag there too.
  SAVED_CFLAGS="$SAVED_CFLAGS -fexperimental-late-parse-attributes"
fi

dnl ---------------------------------------------------------------------------
dnl Compute sized types for current CPU and compiler options
dnl ---------------------------------------------------------------------------

# Obtain the size of 'size_t' and define as SIZEOF_SIZE_T.  Result is
# available in ac_cv_sizeof_size_t
AC_CHECK_SIZEOF([size_t])


# C99 fixed-size integer types
INT8_T='int8_t'
UINT8_T='uint8_t'

INT16_T='int16_t'
UINT16_T='uint16_t'

INT32_T='int32_t'
UINT32_T='uint32_t'

INT64_T='int64_t'
UINT64_T='uint64_t'

if test $ac_cv_sizeof_size_t -eq 4
then
  SSIZE_T='int32_t'
elif test $ac_cv_sizeof_size_t -eq 8
then
  SSIZE_T='int64_t'
else
  AC_MSG_ERROR([Unsupported size_t size ${ac_cv_sizeof_size_t}; please add support])
fi


# Determine TIFF equivalent of ssize_t
AC_MSG_CHECKING(for signed size type)
AC_MSG_RESULT($SSIZE_T)
AC_DEFINE_UNQUOTED(TIFF_SSIZE_T,$SSIZE_T,[Signed size type])

dnl Checks for library functions.
AC_CHECK_FUNCS([mmap setmode])
AC_FUNC_STRERROR_R

dnl Will use local replacements for unavailable functions
AC_REPLACE_FUNCS(getopt)

dnl ---------------------------------------------------------------------------
dnl Configure legacy tifconf.h HOST_BIGENDIAN.
dnl ---------------------------------------------------------------------------
if test "$ac_cv_c_bigendian" = yes ; then
    HOST_BIGENDIAN=1
else
    HOST_BIGENDIAN=0
fi
AC_DEFINE_UNQUOTED(HOST_BIGENDIAN,$HOST_BIGENDIAN,[Native cpu byte order: 1 if big-endian (Motorola) or 0 if little-endian (Intel)])

dnl ---------------------------------------------------------------------------
dnl Make the POSIX.2 features available.
dnl ---------------------------------------------------------------------------
#_POSIX_C_SOURCE=2
#AC_DEFINE_UNQUOTED(_POSIX_C_SOURCE, $_POSIX_C_SOURCE, [Define this macro to a positive integer to control which POSIX functionality is made available.])

dnl ---------------------------------------------------------------------------
dnl Set the floating point format.
dnl FIXME: write appropriate test.
dnl ---------------------------------------------------------------------------
HAVE_IEEEFP=1
AC_DEFINE_UNQUOTED(HAVE_IEEEFP, $HAVE_IEEEFP, [Define as 0 or 1 according to the floating point format supported by the machine])

dnl ---------------------------------------------------------------------------
dnl Enable run-time paths to libraries usage.
dnl ---------------------------------------------------------------------------

AC_ARG_ENABLE(rpath,
	      AS_HELP_STRING([--enable-rpath],
			     [Enable runtime linker paths (-R libtool option)]),
	      [HAVE_RPATH=$enableval], [HAVE_RPATH=no])
AM_CONDITIONAL(HAVE_RPATH, test "$HAVE_RPATH" = "yes")

dnl ---------------------------------------------------------------------------
dnl Support large files.
dnl ---------------------------------------------------------------------------

AC_SYS_LARGEFILE

dnl ---------------------------------------------------------------------------
dnl Point to path where we should install documentation.
dnl ---------------------------------------------------------------------------

LIBTIFF_DOCDIR=\${prefix}/share/doc/${PACKAGE}-${LIBTIFF_VERSION}

AC_ARG_WITH(docdir,
	    AS_HELP_STRING([--with-docdir=DIR],
			   [directory where documentation should be installed]),,)
if test "x$with_docdir" != "x" ; then
  LIBTIFF_DOCDIR=$with_docdir
fi
 
AC_SUBST(LIBTIFF_DOCDIR)


dnl ---------------------------------------------------------------------------
dnl Enable or disable parts of the build
dnl ---------------------------------------------------------------------------

AC_ARG_ENABLE(tools,
              AS_HELP_STRING([--disable-tools],
                             [Disable building of tools]),
                             [TIFF_TOOLS=$enableval], [TIFF_TOOLS=yes])
AM_CONDITIONAL(TIFF_TOOLS, test "$TIFF_TOOLS" = "yes")

AC_ARG_ENABLE(tests,
              AS_HELP_STRING([--disable-tests],
                             [Disable building of tests]),
                             [TIFF_TESTS=$enableval], [TIFF_TESTS=yes])
AM_CONDITIONAL(TIFF_TESTS, test "$TIFF_TESTS" = "yes")

AC_ARG_ENABLE(contrib,
              AS_HELP_STRING([--disable-contrib],
                             [Disable building of contrib]),
                             [TIFF_CONTRIB=$enableval], [TIFF_CONTRIB=yes])
AM_CONDITIONAL(TIFF_CONTRIB, test "$TIFF_CONTRIB" = "yes")

AC_ARG_ENABLE(docs,
              AS_HELP_STRING([--disable-docs],
                             [Disable building of docs]),
                             [TIFF_DOCS=$enableval], [TIFF_DOCS=yes])
AM_CONDITIONAL(TIFF_DOCS, test "$TIFF_DOCS" = "yes")


dnl ---------------------------------------------------------------------------
dnl Switch on/off internal codecs.
dnl ---------------------------------------------------------------------------

AC_ARG_ENABLE(ccitt,
	      AS_HELP_STRING([--disable-ccitt],
			     [disable support for CCITT Group 3 & 4 algorithms]),
	      [HAVE_CCITT=$enableval], [HAVE_CCITT=yes])

if test "$HAVE_CCITT" = "yes" ; then
  AC_DEFINE(CCITT_SUPPORT,1,[Support CCITT Group 3 & 4 algorithms])
fi

AC_ARG_ENABLE(packbits,
	      AS_HELP_STRING([--disable-packbits],
			     [disable support for Macintosh PackBits algorithm]),
	      [HAVE_PACKBITS=$enableval], [HAVE_PACKBITS=yes])

if test "$HAVE_PACKBITS" = "yes" ; then
  AC_DEFINE(PACKBITS_SUPPORT,1,[Support Macintosh PackBits algorithm])
fi

AC_ARG_ENABLE(lzw,
	      AS_HELP_STRING([--disable-lzw],
			     [disable support for LZW algorithm]),
	      [HAVE_LZW=$enableval], [HAVE_LZW=yes])

if test "$HAVE_LZW" = "yes" ; then
  AC_DEFINE(LZW_SUPPORT,1,[Support LZW algorithm])
fi

AM_CONDITIONAL(HAVE_LZW, test "$HAVE_LZW" = 'yes')

AC_ARG_ENABLE(thunder,
	      AS_HELP_STRING([--disable-thunder],
			     [disable support for ThunderScan 4-bit RLE algorithm]),
	      [HAVE_THUNDER=$enableval], [HAVE_THUNDER=yes])

if test "$HAVE_THUNDER" = "yes" ; then
  AC_DEFINE(THUNDER_SUPPORT,1,[Support ThunderScan 4-bit RLE algorithm])
fi

HAVE_NEXT=yes

AC_ARG_ENABLE(next,
	      AS_HELP_STRING([--disable-next],
			     [disable support for NeXT 2-bit RLE algorithm]),
	      [HAVE_NEXT=$enableval], [HAVE_NEXT=yes])

if test "$HAVE_NEXT" = "yes" ; then
  AC_DEFINE(NEXT_SUPPORT,1,[Support NeXT 2-bit RLE algorithm])
fi

AC_ARG_ENABLE(logluv,
	      AS_HELP_STRING([--disable-logluv],
			     [disable support for LogLuv high dynamic range encoding]),
	      [HAVE_LOGLUV=$enableval], [HAVE_LOGLUV=yes])

if test "$HAVE_LOGLUV" = "yes" ; then
  AC_DEFINE(LOGLUV_SUPPORT,1,[Support LogLuv high dynamic range encoding])
fi

dnl ---------------------------------------------------------------------------
dnl Switch on/off support for Microsoft Document Imaging
dnl ---------------------------------------------------------------------------

AC_ARG_ENABLE(mdi,
	      AS_HELP_STRING([--disable-mdi],
			     [disable support for Microsoft Document Imaging]),
	      [HAVE_MDI=$enableval], [HAVE_MDI=yes])

if test "$HAVE_MDI" = "yes" ; then
  AC_DEFINE(MDI_SUPPORT,1,[Support Microsoft Document Imaging format])
fi

dnl ---------------------------------------------------------------------------
dnl Check for ZLIB.
dnl ---------------------------------------------------------------------------

HAVE_ZLIB=no

AC_ARG_ENABLE(zlib,
	      AS_HELP_STRING([--disable-zlib],
			     [disable Zlib usage (required for Deflate compression, enabled by default)]),,)
AC_ARG_WITH(zlib-include-dir,
	    AS_HELP_STRING([--with-zlib-include-dir=DIR],
			   [location of Zlib headers]),,)
AC_ARG_WITH(zlib-lib-dir,
	    AS_HELP_STRING([--with-zlib-lib-dir=DIR],
			   [location of Zlib library binary]),,)

if test "x$enable_zlib" != "xno" ; then

  if test "x$with_zlib_lib_dir" != "x" ; then
    LDFLAGS="-L$with_zlib_lib_dir $LDFLAGS"
  fi
  
  AC_CHECK_LIB(z, inflateEnd, [zlib_lib=yes], [zlib_lib=no],)
  if test "$zlib_lib" = "no" -a "x$with_zlib_lib_dir" != "x"; then
    AC_MSG_ERROR([Zlib library not found at $with_zlib_lib_dir])
  fi
    
  if test "x$with_zlib_include_dir" != "x" ; then
    CPPFLAGS="-I$with_zlib_include_dir $CPPFLAGS"
  fi
  AC_CHECK_HEADER(zlib.h, [zlib_h=yes], [zlib_h=no])
  if test "$zlib_h" = "no" -a "x$with_zlib_include_dir" != "x" ; then
    AC_MSG_ERROR([Zlib headers not found at $with_zlib_include_dir])
  fi

  if test "$zlib_lib" = "yes" -a "$zlib_h" = "yes" ; then
    HAVE_ZLIB=yes
  fi

fi

if test "x$enable_zlib" = "xyes" -a "$HAVE_ZLIB" != "yes" ; then
  AC_MSG_ERROR([Zlib support requested but zlib was not found; use --with-zlib-include-dir and --with-zlib-lib-dir, or --disable-zlib])
fi

if test "$HAVE_ZLIB" = "yes" ; then
  AC_DEFINE(ZIP_SUPPORT,1,[Support Deflate compression])
  LIBS="-lz $LIBS"
  tiff_libs_private="-lz ${tiff_libs_private}"
  tiff_requires_private="zlib ${tiff_requires_private}"

  if test "$HAVE_RPATH" = "yes" -a "x$with_zlib_lib_dir" != "x" ; then
    LIBDIR="-R $with_zlib_lib_dir $LIBDIR"
  fi

fi

dnl ---------------------------------------------------------------------------
dnl Check for libdeflate.
dnl ---------------------------------------------------------------------------

HAVE_LIBDEFLATE=no

AC_ARG_ENABLE(libdeflate,
	      AS_HELP_STRING([--disable-libdeflate],
			     [disable libdeflate usage (optional for faster Deflate support (still requires zlib), enabled by default)]),,)
AC_ARG_WITH(libdeflate-include-dir,
	    AS_HELP_STRING([--with-libdeflate-include-dir=DIR],
			   [location of libdeflate headers]),,)
AC_ARG_WITH(libdeflate-lib-dir,
	    AS_HELP_STRING([--with-libdeflate-lib-dir=DIR],
			   [location of libdeflate library binary]),,)

if test "x$enable_libdeflate" != "xno" ; then

  if test "x$with_libdeflate_lib_dir" != "x" ; then
    LDFLAGS="-L$with_libdeflate_lib_dir $LDFLAGS"
  fi

  AC_CHECK_LIB(deflate, libdeflate_zlib_decompress, [libdeflate_lib=yes], [libdeflate_lib=no],)
  if test "$libdeflate_lib" = "no" -a "x$with_libdeflate_lib_dir" != "x"; then
    AC_MSG_ERROR([libdeflate library not found at $with_libdeflate_lib_dir])
  fi

  if test "x$with_libdeflate_include_dir" != "x" ; then
    CPPFLAGS="-I$with_libdeflate_include_dir $CPPFLAGS"
  fi
  AC_CHECK_HEADER(libdeflate.h, [libdeflate_h=yes], [libdeflate_h=no])
  if test "$libdeflate_h" = "no" -a "x$with_libdeflate_include_dir" != "x" ; then
    AC_MSG_ERROR([libdeflate headers not found at $with_libdeflate_include_dir])
  fi

  if test "$libdeflate_lib" = "yes" -a "$libdeflate_h" = "yes" ; then
    HAVE_LIBDEFLATE=yes
  fi

fi

if test "$HAVE_LIBDEFLATE" = "yes" -a "$HAVE_ZLIB" = "no" ; then
  AC_MSG_WARN([libdeflate available but zlib is not. libdeflate cannot be used])
  HAVE_LIBDEFLATE=no
fi

if test "x$enable_libdeflate" = "xyes" -a "$HAVE_LIBDEFLATE" != "yes" ; then
  AC_MSG_ERROR([libdeflate support requested but libdeflate was not found or zlib support is not available; use --with-libdeflate-include-dir and --with-libdeflate-lib-dir, enable zlib, or --disable-libdeflate])
fi

if test "$HAVE_LIBDEFLATE" = "yes" ; then
  AC_DEFINE(LIBDEFLATE_SUPPORT,1,[Support libdeflate enhanced compression])
  LIBS="-ldeflate $LIBS"
  tiff_libs_private="-ldeflate ${tiff_libs_private}"
  tiff_requires_private="libdeflate ${tiff_requires_private}"

  if test "$HAVE_RPATH" = "yes" -a "x$with_libdeflate_lib_dir" != "x" ; then
    LIBDIR="-R $with_libdeflate_lib_dir $LIBDIR"
  fi

fi

dnl ---------------------------------------------------------------------------
dnl Check for Pixar log-format algorithm.
dnl ---------------------------------------------------------------------------

AC_ARG_ENABLE(pixarlog,
	      AS_HELP_STRING([--disable-pixarlog],
			     [disable support for Pixar log-format algorithm (requires Zlib)]),
	      [HAVE_PIXARLOG=$enableval], [HAVE_PIXARLOG=yes])

if test "$HAVE_ZLIB" = "yes" -a "$HAVE_PIXARLOG" = "yes" ; then
  AC_DEFINE(PIXARLOG_SUPPORT, 1,
	    [Support Pixar log-format algorithm (requires Zlib)])
else
  HAVE_PIXARLOG=no
fi

if test "x$enable_pixarlog" = "xyes" -a "$HAVE_PIXARLOG" != "yes" ; then
  AC_MSG_ERROR([PixarLog support requested but it requires zlib support, which is not available; enable zlib or use --disable-pixarlog])
fi

AM_CONDITIONAL(HAVE_PIXARLOG, test "$HAVE_PIXARLOG" = 'yes')

dnl ---------------------------------------------------------------------------
dnl Check for JPEG.
dnl ---------------------------------------------------------------------------

HAVE_JPEG=no
HAVE_JPEGTURBO_DUAL_MODE_8_12=no
HAVE_JPEGTURBO_LOSSLESS_16=no
HAVE_JPEGTURBO_LOSSLESS_16_ANY_PRECISION=no

AC_ARG_ENABLE(jpeg,
	      AS_HELP_STRING([--disable-jpeg],
			     [disable IJG JPEG library usage (required for JPEG compression, enabled by default)]),,)
AC_ARG_WITH(jpeg-include-dir,
	    AS_HELP_STRING([--with-jpeg-include-dir=DIR],
			   [location of IJG JPEG library headers]),,)
AC_ARG_WITH(jpeg-lib-dir,
	    AS_HELP_STRING([--with-jpeg-lib-dir=DIR],
			   [location of IJG JPEG library binary]),,)

if test "x$enable_jpeg" != "xno" ; then

  if test "x$with_jpeg_lib_dir" != "x" ; then
    LDFLAGS="-L$with_jpeg_lib_dir $LDFLAGS"
  
  fi
  
  AC_CHECK_LIB(jpeg, jpeg_read_scanlines, [jpeg_lib=yes], [jpeg_lib=no],)
  if test "$jpeg_lib" = "no" -a "x$with_jpeg_lib_dir" != "x" ; then
    AC_MSG_ERROR([IJG JPEG library not found at $with_jpeg_lib_dir])
  fi
    
  if test "x$with_jpeg_include_dir" != "x" ; then
    CPPFLAGS="-I$with_jpeg_include_dir $CPPFLAGS"
  fi
  AC_CHECK_HEADER(jpeglib.h, [jpeg_h=yes], [jpeg_h=no])
  if test "$jpeg_h" = "no" -a "x$with_jpeg_include_dir" != "x" ; then
    AC_MSG_ERROR([IJG JPEG library headers not found at $with_jpeg_include_dir])
  fi

  if test "$jpeg_lib" = "yes" -a "$jpeg_h" = "yes" ; then
    dnl Check for jpeg12_read_scanlines which has been added in libjpeg-turbo 3.0
    dnl for dual 8/12 bit mode.
    AC_CHECK_LIB(jpeg, jpeg12_read_scanlines, [HAVE_JPEGTURBO_DUAL_MODE_8_12=yes], [HAVE_JPEGTURBO_DUAL_MODE_8_12=no],)
    dnl libjpeg-turbo 3.0 also adds lossless JPEG and the jpeg16_* functions
    dnl for 16-bit lossless data.  libjpeg-turbo 2.x has neither.
    if test "$HAVE_JPEGTURBO_DUAL_MODE_8_12" = "yes"; then
      AC_CHECK_LIB(jpeg, jpeg16_read_scanlines,
        [AC_CHECK_LIB(jpeg, jpeg16_write_scanlines,
          [AC_CHECK_LIB(jpeg, jpeg_enable_lossless,
            [HAVE_JPEGTURBO_LOSSLESS_16=yes],,)],,)],,)
    fi
    dnl Lossless JPEG in libjpeg-turbo 3.0 supports only 8-, 12- and 16-bit
    dnl data precision; 3.1 (3.0.90) adds the precisions in between, so that
    dnl the jpeg16_* functions also handle 13 to 15 bits.  Only the tests use
    dnl this: libjpeg rejects an unsupported precision when it reads the
    dnl JPEG header.
    if test "$HAVE_JPEGTURBO_LOSSLESS_16" = "yes"; then
      AC_MSG_CHECKING([for libjpeg-turbo 3.1 or later])
      AC_COMPILE_IFELSE([AC_LANG_PROGRAM([[
#include <stddef.h>
#include <stdio.h>
#include <jpeglib.h>
#if !defined(LIBJPEG_TURBO_VERSION_NUMBER) || LIBJPEG_TURBO_VERSION_NUMBER < 3000090
#error libjpeg-turbo 3.1 or later is required
#endif
]], [[]])],
        [HAVE_JPEGTURBO_LOSSLESS_16_ANY_PRECISION=yes])
      AC_MSG_RESULT([$HAVE_JPEGTURBO_LOSSLESS_16_ANY_PRECISION])
    fi
    HAVE_JPEG=yes
  fi

fi

if test "x$enable_jpeg" = "xyes" -a "$HAVE_JPEG" != "yes" ; then
  AC_MSG_ERROR([JPEG support requested but the IJG JPEG library was not found; use --with-jpeg-include-dir and --with-jpeg-lib-dir, or --disable-jpeg])
fi

if test "$HAVE_JPEG" = "yes" ; then
  AC_DEFINE(JPEG_SUPPORT,1,[Support JPEG compression (requires IJG JPEG library)])
  LIBS="-ljpeg $LIBS"
  tiff_libs_private="-ljpeg ${tiff_libs_private}"
  tiff_requires_private="libjpeg ${tiff_requires_private}"

  if test "$HAVE_RPATH" = "yes" -a "x$with_jpeg_lib_dir" != "x" ; then
    LIBDIR="-R $with_jpeg_lib_dir $LIBDIR"
  fi

  if test "$HAVE_JPEGTURBO_DUAL_MODE_8_12" = "yes"; then
      AC_DEFINE(HAVE_JPEGTURBO_DUAL_MODE_8_12,1,[libjpeg-turbo >= 3.0 dual mode enabled])
  fi
  if test "$HAVE_JPEGTURBO_LOSSLESS_16" = "yes"; then
      AC_DEFINE(HAVE_JPEGTURBO_LOSSLESS_16,1,[libjpeg-turbo >= 3.0 16-bit lossless mode enabled])
  fi
fi

AM_CONDITIONAL(HAVE_JPEG, test "$HAVE_JPEG" = 'yes')
AM_CONDITIONAL(HAVE_JPEGTURBO_DUAL_MODE_8_12, test "$HAVE_JPEGTURBO_DUAL_MODE_8_12" = 'yes')
AM_CONDITIONAL(HAVE_JPEGTURBO_LOSSLESS_16, test "$HAVE_JPEGTURBO_LOSSLESS_16" = 'yes')
AM_CONDITIONAL(HAVE_JPEGTURBO_LOSSLESS_16_ANY_PRECISION, test "$HAVE_JPEGTURBO_LOSSLESS_16_ANY_PRECISION" = 'yes')

dnl ---------------------------------------------------------------------------
dnl Check for Old JPEG.
dnl ---------------------------------------------------------------------------

AC_ARG_ENABLE(old-jpeg,
	      AS_HELP_STRING([--disable-old-jpeg],
			     [disable support for Old JPEG compression (read-only, enabled by default)]),
	      [HAVE_OJPEG=${enableval}], [HAVE_OJPEG=yes])

if test "$HAVE_JPEG" = "yes" -a "$HAVE_OJPEG" = "yes" ; then
  AC_DEFINE(OJPEG_SUPPORT, 1,
	    [Support Old JPEG compression (read-only)])
else
  HAVE_OJPEG=no
fi

if test "x$enable_old_jpeg" = "xyes" -a "$HAVE_OJPEG" != "yes" ; then
  AC_MSG_ERROR([Old JPEG support requested but it requires JPEG support, which is not available; enable jpeg or use --disable-old-jpeg])
fi

dnl ---------------------------------------------------------------------------
dnl Check for JBIG-KIT.
dnl ---------------------------------------------------------------------------

HAVE_JBIG=no

AC_ARG_ENABLE(jbig,
	      AS_HELP_STRING([--disable-jbig],
			     [disable JBIG-KIT usage (required for ISO JBIG compression, enabled by default)]),,)
AC_ARG_WITH(jbig-include-dir,
	    AS_HELP_STRING([--with-jbig-include-dir=DIR],
			   [location of JBIG-KIT headers]),,)
AC_ARG_WITH(jbig-lib-dir,
	    AS_HELP_STRING([--with-jbig-lib-dir=DIR],
			   [location of JBIG-KIT library binary]),,)

if test "x$enable_jbig" != "xno" ; then

  if test "x$with_jbig_lib_dir" != "x" ; then
    LDFLAGS="-L$with_jbig_lib_dir $LDFLAGS"
  
  fi
  
  AC_CHECK_LIB(jbig, jbg_dec_init, [jbig_lib=yes], [jbig_lib=no],)
  if test "$jbig_lib" = "no" -a "x$with_jbig_lib_dir" != "x" ; then
    AC_MSG_ERROR([JBIG-KIT library not found at $with_jbig_lib_dir])
  fi
    
  if test "x$with_jbig_include_dir" != "x" ; then
    CPPFLAGS="-I$with_jbig_include_dir $CPPFLAGS"
  fi
  AC_CHECK_HEADER(jbig.h, [jbig_h=yes], [jbig_h=no])
  if test "$jbig_h" = "no" -a "x$with_jbig_include_dir" != "x" ; then
    AC_MSG_ERROR([JBIG-KIT library headers not found at $with_jbig_include_dir])
  fi

  if test "$jbig_lib" = "yes" -a "$jbig_h" = "yes" ; then
    HAVE_JBIG=yes
  fi

fi

if test "x$enable_jbig" = "xyes" -a "$HAVE_JBIG" != "yes" ; then
  AC_MSG_ERROR([JBIG support requested but the JBIG-KIT library was not found; use --with-jbig-include-dir and --with-jbig-lib-dir, or --disable-jbig])
fi

if test "$HAVE_JBIG" = "yes" ; then
  AC_DEFINE(JBIG_SUPPORT,1,[Support ISO JBIG compression (requires JBIG-KIT library)])
  LIBS="-ljbig $LIBS"
  tiff_libs_private="-ljbig ${tiff_libs_private}"

  if test "$HAVE_RPATH" = "yes" -a "x$with_jbig_lib_dir" != "x" ; then
    LIBDIR="-R $with_jbig_lib_dir $LIBDIR"
  fi

  # Older versions of jbigkit lack jbg_newlen
  AC_CHECK_FUNCS([jbg_newlen])

fi

AM_CONDITIONAL(HAVE_JBIG, test "$HAVE_JBIG" = 'yes')

dnl ---------------------------------------------------------------------------
dnl Check for liblerc.
dnl ---------------------------------------------------------------------------

HAVE_LERC=no
lerc_cxx_link=no

AC_ARG_ENABLE(lerc,
      AS_HELP_STRING([--disable-lerc],
         [disable liblerc usage (required for lerc compression, enabled by default)]),,)
AC_ARG_WITH(lerc-include-dir,
      AS_HELP_STRING([--with-lerc-include-dir=DIR],
         [location of liblerc headers]),,)
AC_ARG_WITH(lerc-lib-dir,
	    AS_HELP_STRING([--with-lerc-lib-dir=DIR],
			   [location of liblerc library binary]),,)

if test "x$enable_lerc" != "xno" ; then

  if test "x$with_lerc_lib_dir" != "x" ; then
    LDFLAGS="-L$with_lerc_lib_dir $LDFLAGS"
  fi

  lerc_lib=no
  for lerc_lib_name in LercLib Lerc; do
    AC_CHECK_LIB("$lerc_lib_name", lerc_decode, [lerc_lib=yes], [lerc_lib=no],)
    if test "$lerc_lib" = "yes" ; then
      break
    fi
  done

  dnl libLerc is written in C++.  A static libLerc cannot be linked
  dnl without the C++ runtime library, so if it cannot be linked alone, try
  dnl each C++ runtime library with it.  The runtime library is then linked
  dnl with libtiff, and passed on (by libtool and in libtiff-4.pc) to
  dnl anything linking a static libtiff.
  if test "$lerc_lib" = "no" ; then
    for lerc_cxx_lib in -lstdc++ -lc++; do
      for lerc_lib_name in LercLib Lerc; do
        AC_MSG_CHECKING([for lerc_decode in -l$lerc_lib_name with $lerc_cxx_lib])
        tiff_save_LIBS="$LIBS"
        LIBS="-l$lerc_lib_name $lerc_cxx_lib $LIBS"
        AC_LINK_IFELSE([AC_LANG_CALL([], [lerc_decode])],
                       [lerc_lib=yes], [])
        LIBS="$tiff_save_LIBS"
        AC_MSG_RESULT([$lerc_lib])
        if test "$lerc_lib" = "yes" ; then
          lerc_cxx_link=yes
          break 2
        fi
      done
    done
  fi
  if test "$lerc_lib" = "no" -a "x$with_lerc_lib_dir" != "x"; then
    AC_MSG_ERROR([lerc library not found at $with_lerc_lib_dir])
  fi

  if test "x$with_lerc_include_dir" != "x" ; then
    CPPFLAGS="-I$with_lerc_include_dir $CPPFLAGS"
  fi
  AC_CHECK_HEADER(Lerc_c_api.h, [lerc_c_api_h=yes], [lerc_c_api_h=no])
  if test "$lerc_c_api_h" = "no" -a "x$with_lerc_include_dir" != "x" ; then
    AC_MSG_ERROR([Liblerc headers not found at $with_lerc_include_dir])
  fi

  if test "$lerc_lib" = "yes" -a "$lerc_c_api_h" = "yes" ; then
    HAVE_LERC=yes
  fi

fi

dnl LERC applies Deflate compression with zlib (tif_lerc.c calls it
dnl directly), so it cannot be built without zlib support.
if test "$HAVE_LERC" = "yes" -a "$HAVE_ZLIB" != "yes" ; then
  AC_MSG_WARN([liblerc available but zlib is not. LERC cannot be used])
  HAVE_LERC=no
fi

if test "x$enable_lerc" = "xyes" -a "$HAVE_LERC" != "yes" ; then
  AC_MSG_ERROR([LERC support requested but liblerc was not found or zlib support is not available; use --with-lerc-include-dir and --with-lerc-lib-dir, enable zlib, or --disable-lerc])
fi

if test "$HAVE_LERC" = "yes" ; then
  AC_DEFINE(LERC_SUPPORT,1,[Support lerc compression])
  if test "$lerc_cxx_link" = "yes"; then
    LIBS="-l${lerc_lib_name} ${lerc_cxx_lib} $LIBS"
    tiff_libs_private="-l${lerc_lib_name} ${lerc_cxx_lib} ${tiff_libs_private}"
  else
    LIBS="-l${lerc_lib_name} $LIBS"
    tiff_libs_private="-l${lerc_lib_name} ${tiff_libs_private}"
  fi
  tiff_requires_private="Lerc ${tiff_requires_private}"

  if test "$HAVE_RPATH" = "yes" -a "x$with_lerc_lib_dir" != "x" ; then
    LIBDIR="-R $with_lerc_lib_dir $LIBDIR"
  fi

  dnl Lerc_c_api.h uses LERC_STATIC to declare the functions without
  dnl dllimport on Windows: needed for a static libLerc.  As with CMake, it is
  dnl also assumed that a static-only libtiff uses a static libLerc.
  if test "$lerc_cxx_link" = "yes" -o "$enable_shared" = "no"; then
    AC_DEFINE([LERC_STATIC], 1, [Define to 1 when libLerc is a static library.])
  fi
else
  lerc_cxx_link=no
fi

AM_CONDITIONAL(HAVE_LERC, test "$HAVE_LERC" = 'yes')

dnl ---------------------------------------------------------------------------
dnl Check for liblzma2.
dnl ---------------------------------------------------------------------------

HAVE_LZMA=no

AC_ARG_ENABLE(lzma,
	      AS_HELP_STRING([--disable-lzma],
			     [disable liblzma usage (required for LZMA2 compression, enabled by default)]),,)
AC_ARG_WITH(lzma-include-dir,
	    AS_HELP_STRING([--with-lzma-include-dir=DIR],
			   [location of liblzma headers]),,)
AC_ARG_WITH(lzma-lib-dir,
	    AS_HELP_STRING([--with-lzma-lib-dir=DIR],
			   [location of liblzma library binary]),,)

if test "x$enable_lzma" != "xno" ; then

  if test "x$with_lzma_lib_dir" != "x" ; then
    LDFLAGS="-L$with_lzma_lib_dir $LDFLAGS"
  fi
  
  AC_CHECK_LIB(lzma, lzma_code, [lzma_lib=yes], [lzma_lib=no],)
  if test "$lzma_lib" = "no" -a "x$with_lzma_lib_dir" != "x"; then
    AC_MSG_ERROR([lzma library not found at $with_lzma_lib_dir])
  fi
    
  if test "x$with_lzma_include_dir" != "x" ; then
    CPPFLAGS="-I$with_lzma_include_dir $CPPFLAGS"
  fi
  AC_CHECK_HEADER(lzma.h, [lzma_h=yes], [lzma_h=no])
  if test "$lzma_h" = "no" -a "x$with_lzma_include_dir" != "x" ; then
    AC_MSG_ERROR([Liblzma headers not found at $with_lzma_include_dir])
  fi

  if test "$lzma_lib" = "yes" -a "$lzma_h" = "yes" ; then
    HAVE_LZMA=yes
  fi

fi

if test "x$enable_lzma" = "xyes" -a "$HAVE_LZMA" != "yes" ; then
  AC_MSG_ERROR([LZMA2 support requested but liblzma was not found; use --with-lzma-include-dir and --with-lzma-lib-dir, or --disable-lzma])
fi

if test "$HAVE_LZMA" = "yes" ; then
  AC_DEFINE(LZMA_SUPPORT,1,[Support LZMA2 compression])
  LIBS="-llzma $LIBS"
  tiff_libs_private="-llzma ${tiff_libs_private}"
  tiff_requires_private="liblzma ${tiff_requires_private}"

  if test "$HAVE_RPATH" = "yes" -a "x$with_lzma_lib_dir" != "x" ; then
    LIBDIR="-R $with_lzma_lib_dir $LIBDIR"
  fi

fi

AM_CONDITIONAL(HAVE_LZMA, test "$HAVE_LZMA" = 'yes')

dnl ---------------------------------------------------------------------------
dnl Check for libzstd.
dnl ---------------------------------------------------------------------------

HAVE_ZSTD=no

AC_ARG_ENABLE(zstd,
	      AS_HELP_STRING([--disable-zstd],
			     [disable libzstd usage (required for zstd compression, enabled by default)]),,)
AC_ARG_WITH(zstd-include-dir,
	    AS_HELP_STRING([--with-zstd-include-dir=DIR],
			   [location of libzstd headers]),,)
AC_ARG_WITH(zstd-lib-dir,
	    AS_HELP_STRING([--with-zstd-lib-dir=DIR],
			   [location of libzstd library binary]),,)

if test "x$enable_zstd" != "xno" ; then

  if test "x$with_zstd_lib_dir" != "x" ; then
    LDFLAGS="-L$with_zstd_lib_dir $LDFLAGS"
  fi
  
  AC_CHECK_LIB(zstd, ZSTD_decompressStream, [zstd_lib=yes], [zstd_lib=no],)
  if test "$zstd_lib" = "no" -a "x$with_zstd_lib_dir" != "x"; then
    AC_MSG_ERROR([zstd library not found at $with_zstd_lib_dir])
  fi
    
  if test "x$with_zstd_include_dir" != "x" ; then
    CPPFLAGS="-I$with_zstd_include_dir $CPPFLAGS"
  fi
  AC_CHECK_HEADER(zstd.h, [zstd_h=yes], [zstd_h=no])
  if test "$zstd_h" = "no" -a "x$with_zstd_include_dir" != "x" ; then
    AC_MSG_ERROR([Libzstd headers not found at $with_zstd_include_dir])
  fi

  if test "$zstd_lib" = "yes" -a "$zstd_h" = "yes" ; then
    HAVE_ZSTD=yes
  fi

fi

if test "x$enable_zstd" = "xyes" -a "$HAVE_ZSTD" != "yes" ; then
  AC_MSG_ERROR([ZSTD support requested but libzstd was not found; use --with-zstd-include-dir and --with-zstd-lib-dir, or --disable-zstd])
fi

if test "$HAVE_ZSTD" = "yes" ; then
  AC_DEFINE(ZSTD_SUPPORT,1,[Support zstd compression])
  LIBS="-lzstd $LIBS"
  tiff_libs_private="-lzstd ${tiff_libs_private}"
  tiff_requires_private="libzstd ${tiff_requires_private}"

  if test "$HAVE_RPATH" = "yes" -a "x$with_zstd_lib_dir" != "x" ; then
    LIBDIR="-R $with_zstd_lib_dir $LIBDIR"
  fi

fi

AM_CONDITIONAL(HAVE_ZSTD, test "$HAVE_ZSTD" = 'yes')

dnl ---------------------------------------------------------------------------
dnl Check for libwebp.
dnl ---------------------------------------------------------------------------

HAVE_WEBP=no

AC_ARG_ENABLE(webp,
	      AS_HELP_STRING([--disable-webp],
			     [disable libwebp usage (required for webp compression, enabled by default)]),,)
AC_ARG_WITH(webp-include-dir,
	    AS_HELP_STRING([--with-webp-include-dir=DIR],
			   [location of libwebp headers]),,)
AC_ARG_WITH(webp-lib-dir,
	    AS_HELP_STRING([--with-webp-lib-dir=DIR],
			   [location of libwebp library binary]),,)

if test "x$enable_webp" != "xno" ; then

  if test "x$with_webp_lib_dir" != "x" ; then
    LDFLAGS="-L$with_webp_lib_dir $LDFLAGS"
  fi
  
  AC_CHECK_LIB(webp, WebPDecode, [webp_lib=yes], [webp_lib=no],)
  if test "$webp_lib" = "no" -a "x$with_webp_lib_dir" != "x"; then
    AC_MSG_ERROR([webp library not found at $with_webp_lib_dir])
  fi
    
  if test "x$with_webp_include_dir" != "x" ; then
    CPPFLAGS="-I$with_webp_include_dir $CPPFLAGS"
  fi
  AC_CHECK_HEADER(webp/decode.h, [webp_h=yes], [webp_h=no])
  if test "$webp_h" = "no" -a "x$with_webp_include_dir" != "x" ; then
    AC_MSG_ERROR([Libwebp headers not found at $with_webp_include_dir])
  fi

  if test "$webp_lib" = "yes" -a "$webp_h" = "yes" ; then
    HAVE_WEBP=yes
  fi

fi

if test "x$enable_webp" = "xyes" -a "$HAVE_WEBP" != "yes" ; then
  AC_MSG_ERROR([WEBP support requested but libwebp was not found; use --with-webp-include-dir and --with-webp-lib-dir, or --disable-webp])
fi

if test "$HAVE_WEBP" = "yes" ; then
  AC_DEFINE(WEBP_SUPPORT,1,[Support webp compression])
  LIBS="-lwebp $LIBS"
  tiff_libs_private="-lwebp ${tiff_libs_private}"
  tiff_requires_private="libwebp ${tiff_requires_private}"

  if test "$HAVE_RPATH" = "yes" -a "x$with_webp_lib_dir" != "x" ; then
    LIBDIR="-R $with_webp_lib_dir $LIBDIR"
  fi

fi

AM_CONDITIONAL(HAVE_WEBP, test "$HAVE_WEBP" = 'yes')

dnl ---------------------------------------------------------------------------
dnl Should 8/12 bit jpeg mode be enabled?
dnl This should not be used starting with libjpeg-turbo >= 3.0 that has
dnl built-in support for dual mode.
dnl ---------------------------------------------------------------------------

if test "$HAVE_JPEGTURBO_DUAL_MODE_8_12" = "no"; then
    HAVE_JPEG12=no

    AC_ARG_ENABLE(jpeg12,
              AS_HELP_STRING([--enable-jpeg12],
                     [enable libjpeg 8/12bit dual mode (not to be used with libjpeg-turbo >= 3.0)]),,)
    AC_ARG_WITH(jpeg12-include-dir,
            AS_HELP_STRING([--with-jpeg12-include-dir=DIR],
                   [location of libjpeg 12bit headers]),,)
    AC_ARG_WITH(jpeg12-lib,
            AS_HELP_STRING([--with-jpeg12-lib=LIBRARY],
                   [path to libjpeg 12bit library]),,)

    if test "x$enable_jpeg12" = "xyes" ; then

      if test "x$with_jpeg12_lib" != "x" ; then
        LIBS="$with_jpeg12_lib $LIBS"
      fi
      
      HAVE_JPEG12=yes

      AC_DEFINE(JPEG_DUAL_MODE_8_12,1,[8/12 bit libjpeg dual mode enabled])
      if test "x$with_jpeg12_include_dir" != "x" ; then
        AC_DEFINE_UNQUOTED(LIBJPEG_12_PATH,"$with_jpeg12_include_dir/jpeglib.h",[12bit libjpeg primary include file with path])
      fi
    fi
fi

AM_CONDITIONAL(HAVE_JPEG12, test "$HAVE_JPEG12" = 'yes')

dnl ---------------------------------------------------------------------------
dnl Check for C++.
dnl ---------------------------------------------------------------------------

dnl C++ is optional: it is used for the C++ stream API and the unit tests.
dnl AC_PROG_CXX (from LT_LANG) sets CXX even if there is no C++ compiler,
dnl so check that it works.
AC_LANG_PUSH([C++])
AC_MSG_CHECKING([whether the C++ compiler works])
AC_COMPILE_IFELSE([AC_LANG_PROGRAM([[#include <string>]],
                                   [[std::string s("x"); return s.size() != 1;]])],
                  [tiff_cxx_works=yes], [tiff_cxx_works=no])
AC_MSG_RESULT([$tiff_cxx_works])
AC_LANG_POP([C++])

dnl As with the CMake tiff-cxx option, enabled by default if there is a
dnl working C++ compiler.
AC_ARG_ENABLE(cxx,
	      AS_HELP_STRING([--enable-cxx],
			     [enable C++ stream API building (requires C++ compiler; default: enabled if a C++ compiler is found)]),
	      [HAVE_CXX=$enableval], [HAVE_CXX=$tiff_cxx_works])

if test "$HAVE_CXX" = "yes" ; then
  if test "$tiff_cxx_works" != "yes" ; then
    AC_MSG_ERROR([--enable-cxx requires a C++ compiler, which was not found; set CXX, or use --disable-cxx])
  fi
  AC_DEFINE(CXX_SUPPORT, 1, [Support C++ stream API (requires C++ compiler)])
else
  HAVE_CXX=no
fi

AM_CONDITIONAL(HAVE_CXX, test "$HAVE_CXX" = "yes")

dnl ---------------------------------------------------------------------------
dnl Check for Google Test (unit tests).
dnl ---------------------------------------------------------------------------

AC_ARG_ENABLE([unit-tests],
	      AS_HELP_STRING([--enable-unit-tests@<:@=yes|no|auto@:>@],
			     [build the Google Test unit tests (requires C++ and gtest; default: auto)]),
	      [enable_unit_tests=$enableval], [enable_unit_tests=auto])

case "$enable_unit_tests" in
  yes|no|auto) ;;
  *) AC_MSG_ERROR([invalid value '$enable_unit_tests' for --enable-unit-tests (use yes, no or auto)]) ;;
esac

dnl The unit and system tests are part of the tests: --disable-tests
dnl disables them, as with the CMake tiff-tests option.
if test "$TIFF_TESTS" != "yes" ; then
  if test "x$enable_unit_tests" = "xyes" ; then
    AC_MSG_ERROR([--enable-unit-tests requires the tests; do not use --disable-tests])
  fi
  enable_unit_tests=no
fi

TIFF_UNITTESTS=no
if test "x$enable_unit_tests" != "xno" ; then
  unit_tests_missing=
  dnl As with CMake, the unit tests need a C++ compiler, but not the C++
  dnl stream API (--enable-cxx).
  if test "x$tiff_cxx_works" != "xyes" ; then
    unit_tests_missing="a C++ compiler"
  else
    PKG_PROG_PKG_CONFIG
    PKG_CHECK_MODULES([GTEST], [gtest_main gtest],
                      [TIFF_UNITTESTS=yes],
                      [unit_tests_missing="Google Test (gtest and gtest_main not found via pkg-config)"])
  fi
  dnl Treat the Google Test headers as system headers, as CMake does for the
  dnl include directories of imported targets, so that the test warning
  dnl flags (with --enable-fatal-warnings) do not apply to them.
  if test "x$TIFF_UNITTESTS" = "xyes" && test "$GXX" = "yes" ; then
    GTEST_CFLAGS=$(echo " $GTEST_CFLAGS" | sed -e 's/ -I */ -isystem /g' -e 's/^ //')
  fi
  if test "x$TIFF_UNITTESTS" != "xyes" ; then
    if test "x$enable_unit_tests" = "xyes" ; then
      AC_MSG_ERROR([unit tests requested but missing prerequisite: $unit_tests_missing])
    else
      AC_MSG_NOTICE([unit tests disabled: missing $unit_tests_missing])
    fi
  fi
fi

AM_CONDITIONAL(TIFF_UNITTESTS, test "$TIFF_UNITTESTS" = "yes")

dnl Whether anything is built with the C++ compiler.
if test "$HAVE_CXX" = "yes" -o "$TIFF_UNITTESTS" = "yes" ; then
  tiff_cxx_used=yes
else
  tiff_cxx_used=no
fi

dnl ---------------------------------------------------------------------------
dnl Check for OpenGL and GLUT.
dnl ---------------------------------------------------------------------------

HAVE_OPENGL=no

AC_ARG_ENABLE(opengl,
	      AS_HELP_STRING([--disable-opengl],
			     [disable OpenGL usage (required by tiffgt, enabled by default)]),,)

if test "x$enable_opengl" != "xno" ; then

  AC_PATH_XTRA

  dnl AX_CHECK_GL sets GL_CFLAGS & GL_LIBS.  Also PTHREAD_LIBS,
  dnl PTHREAD_CFLAGS, & PTHREAD_CC as a side-effect
  AX_CHECK_GL

  dnl AX_CHECK_GLU sets GLU_CFLAGS & GLU_LIBS
  AX_CHECK_GLU

  dnl AX_CHECK_GLUT sets GLUT_CFLAGS & GLUT_LIBS
  AX_CHECK_GLUT

  if test "$no_x" != "yes" -a "$no_gl" != "yes" \
      -a "$no_glu" != "yes" -a "$no_glut" != "yes" ; then
    HAVE_OPENGL=yes
  fi

  dnl Treat the OpenGL headers as system headers, as CMake does for the
  dnl include directories of imported targets, so that the warning options
  dnl (with --enable-fatal-warnings) do not apply to them: freeglut's
  dnl headers, for example, trip -Wundef.
  if test "$HAVE_OPENGL" = "yes" && test "$GCC" = "yes" ; then
    GL_CFLAGS=$(echo " $GL_CFLAGS" | sed -e 's/ -I */ -isystem /g' -e 's/^ //')
    GLU_CFLAGS=$(echo " $GLU_CFLAGS" | sed -e 's/ -I */ -isystem /g' -e 's/^ //')
    GLUT_CFLAGS=$(echo " $GLUT_CFLAGS" | sed -e 's/ -I */ -isystem /g' -e 's/^ //')
  fi
fi

if test "x$enable_opengl" = "xyes" -a "$HAVE_OPENGL" != "yes" ; then
  AC_MSG_ERROR([OpenGL support requested but OpenGL, GLU or GLUT was not found (required by tiffgt); use --disable-opengl to disable it])
fi

AM_CONDITIONAL(HAVE_OPENGL, test "$HAVE_OPENGL" = "yes")

dnl ---------------------------------------------------------------------------
dnl Check for Win32 IO: make sure we have windows.h but not cygwin
dnl ---------------------------------------------------------------------------

AC_ARG_ENABLE(win32-io,
	      AS_HELP_STRING([--disable-win32-io],
			     [disable Win32 I/O (Windows only, enabled by default except for Cygwin)]),,)

AC_CHECK_HEADER(windows.h)

win32_io_ok=no
case "${host_os}" in
    cygwin*)
        if test x"$ac_cv_header_windows_h" = xyes -a "x$enable_win32_io" = xyes ; then 
            win32_io_ok=yes
	fi
        ;;
    *)
        if test x"$ac_cv_header_windows_h" = xyes -a ! "x$enable_win32_io" = xno ; then 
            win32_io_ok=yes
	fi
        ;;
esac

if test "$win32_io_ok" = "yes" ; then
    AC_DEFINE(USE_WIN32_FILEIO,1,[define to use win32 IO system])
fi

AM_CONDITIONAL([WIN32_IO], [test "$win32_io_ok" = yes])

dnl ---------------------------------------------------------------------------
dnl Check for X Athena Widgets
dnl ---------------------------------------------------------------------------

dnl HAVE_XAW=no

dnl ICE_FIND_ATHENA

dnl if test "$no_xaw" != "yes" ; then
dnl   HAVE_XAW=yes
dnl fi

dnl AM_CONDITIONAL(HAVE_XAW, test "$HAVE_XAW" = "yes")

dnl ===========================================================================
dnl ``Orthogonal Features''
dnl ===========================================================================

dnl ---------------------------------------------------------------------------
dnl Default handling of strip chopping support.
dnl ---------------------------------------------------------------------------

AC_ARG_ENABLE(strip-chopping,
	      AS_HELP_STRING([--disable-strip-chopping],
			     [disable support for strip chopping (whether or not to convert single-strip uncompressed images to multiple strips of specified size to reduce memory usage)]),
	      [HAVE_STRIPCHOP=$enableval], [HAVE_STRIPCHOP=yes])
AC_ARG_WITH(default-strip-size,
	    AS_HELP_STRING([--with-default-strip-size=SIZE],
			   [default size of the strip in bytes (when strip chopping enabled) [[default=8192]]]),,)

TIFF_TEST_STRIP_SIZE_DEFAULT=8192

if test "$HAVE_STRIPCHOP" = "yes" \
	-a "x$with_default_strip_size" != "xno"; then
  AC_DEFINE(STRIPCHOP_DEFAULT,TIFF_STRIPCHOP,[Support strip chopping (whether or not to convert single-strip uncompressed images to multiple strips of specified size to reduce memory usage)])

  if test "x$with_default_strip_size" = "x" \
	  -o "x$with_default_strip_size" = "xyes"; then
    with_default_strip_size="8192"
  fi

  AC_DEFINE_UNQUOTED(STRIP_SIZE_DEFAULT,$with_default_strip_size,[Default size of the strip in bytes (when strip chopping enabled)])

  TIFF_TEST_STRIP_SIZE_DEFAULT=$with_default_strip_size

fi

dnl The default strip size the built library uses, for the unit tests.
dnl When STRIP_SIZE_DEFAULT is not defined, tiffiop.h falls back to 8192.
AC_SUBST(TIFF_TEST_STRIP_SIZE_DEFAULT)

dnl ---------------------------------------------------------------------------
dnl Maximum number of TIFF directories that libtiff can browse through
dnl ---------------------------------------------------------------------------

AC_ARG_WITH(max-dir-count,
    AS_HELP_STRING([--with-max-dir-count=SIZE],
       [Maximum number of TIFF directories that libtiff can browse through [[default=1048576]]]),,)

if test "x$with_max_dir_count" = "x" -o "x$with_max_dir_count" = "xyes"; then
    with_max_dir_count="1048576"
fi

AC_DEFINE_UNQUOTED(TIFF_MAX_DIR_COUNT,$with_max_dir_count,[Maximum number of TIFF directories that libtiff can browse through])

dnl ---------------------------------------------------------------------------
dnl Should we try to defer loading of strip/tile offsets and sizes to 
dnl optimize directory scanning?
dnl ---------------------------------------------------------------------------

AC_ARG_ENABLE(defer-strile-load,
	      AS_HELP_STRING([--enable-defer-strile-load],
			     [enable deferred strip/tile offset/size loading (also available at runtime with the 'D' flag of TIFFOpen()]),
	      [HAVE_DEFER_STRILE_LOAD=$enableval], [HAVE_DEFER_STRILE_LOAD=no])

TIFF_TEST_DEFER_STRILE_LOAD_FLAG=

if test "$HAVE_DEFER_STRILE_LOAD" = "yes" ; then
  AC_DEFINE(DEFER_STRILE_LOAD,1,[enable deferred strip/tile offset/size loading])

  TIFF_TEST_DEFER_STRILE_LOAD_FLAG=-DTIFFTEST_DEFER_STRILE_LOAD

fi

dnl Tell the unit tests whether deferred loading is the configured default.
AC_SUBST(TIFF_TEST_DEFER_STRILE_LOAD_FLAG)

dnl ---------------------------------------------------------------------------
dnl Check for support of CHUNKY_STRIP_READ_SUPPORT, a mechanism to allowing
dnl reading large strips (usually one strip files) in chunks when using
dnl TIFFReadScanline().  This is an experimental feature in libtiff 4.0.
dnl ---------------------------------------------------------------------------

AC_ARG_ENABLE(chunky-strip-read,
	      AS_HELP_STRING([--enable-chunky-strip-read],
			     [enable reading large strips in chunks for TIFFReadScanline() (experimental)]),
	      [HAVE_CHUNKY_STRIP_READ=$enableval], [HAVE_CHUNKY_STRIP_READ=no])

if test "$HAVE_CHUNKY_STRIP_READ" = "yes" ; then
  AC_DEFINE(CHUNKY_STRIP_READ_SUPPORT,1,[enable partial strip reading for large strips (experimental)])

fi

dnl ---------------------------------------------------------------------------
dnl Default subifd support.
dnl ---------------------------------------------------------------------------
AC_DEFINE(SUBIFD_SUPPORT,1,[Enable SubIFD tag (330) support])

dnl ---------------------------------------------------------------------------
dnl Default handling of ASSOCALPHA support.
dnl ---------------------------------------------------------------------------

AC_ARG_ENABLE(extrasample-as-alpha,
	      AS_HELP_STRING([--disable-extrasample-as-alpha],
			     [the RGBA interface will treat a fourth sample with no EXTRASAMPLE_ value as being ASSOCALPHA. Many packages produce RGBA files but don't mark the alpha properly]),
	      [HAVE_EXTRASAMPLE_AS_ALPHA=$enableval],
	      [HAVE_EXTRASAMPLE_AS_ALPHA=yes])

if test "$HAVE_EXTRASAMPLE_AS_ALPHA" = "yes" ; then
  AC_DEFINE(DEFAULT_EXTRASAMPLE_AS_ALPHA, 1,
	    [Treat extra sample as alpha (default enabled). The RGBA interface will treat a fourth sample with no EXTRASAMPLE_ value as being ASSOCALPHA. Many packages produce RGBA files but don't mark the alpha properly.])
fi

dnl ---------------------------------------------------------------------------
dnl Default handling of YCbCr subsampling support.
dnl See Bug 168 in Bugzilla, and JPEGFixupTestSubsampling() for details.
dnl ---------------------------------------------------------------------------

AC_ARG_ENABLE(check-ycbcr-subsampling,
	      AS_HELP_STRING([--disable-check-ycbcr-subsampling],
			     [disable picking up YCbCr subsampling info from the JPEG data stream to support files lacking the tag]),
	      [CHECK_JPEG_YCBCR_SUBSAMPLING=$enableval],
	      [CHECK_JPEG_YCBCR_SUBSAMPLING=yes])

if test "$CHECK_JPEG_YCBCR_SUBSAMPLING" = "yes" ; then
  AC_DEFINE(CHECK_JPEG_YCBCR_SUBSAMPLING, 1,
	    [Pick up YCbCr subsampling info from the JPEG data stream to support files lacking the tag (default enabled).])
fi

for python in python3.16 python3.15 python3.14 python3.13 python3.12 python3.11 python3.10 python3.9 python3.8 python3.7 python3.6 python3.5 python3.4 python3.3 python3.2 python3.1 python3.0 python3 python; do
  AC_CHECK_PROGS(PYTHON_BIN, [$python])
  if test "x$PYTHON_BIN" != "x"; then
    break
  fi
done

AC_ARG_ENABLE(sphinx,
              AS_HELP_STRING([--disable-sphinx],
                             [disable building of the sphinx documentation]),
              [BUILD_SPHINX=$enableval],
              [BUILD_SPHINX=yes])



AC_PATH_PROG(SPHINX_BUILD, [sphinx-build], [no])

AM_CONDITIONAL([SPHINX], [test "$BUILD_SPHINX" = yes -a "$SPHINX_BUILD" != no -a "x$PYTHON_BIN" != "x"])

if test "x$PYTHON_BIN" != "x"; then
  AC_MSG_CHECKING([generated manual pages])
  TIFF_MAN1_GEN=$(echo $("$PYTHON_BIN" "${srcdir}/cmake/list-manpages.py" "${srcdir}/doc/sphinx" man | grep "\.1$"))
  TIFF_MAN3_GEN=$(echo $("$PYTHON_BIN" "${srcdir}/cmake/list-manpages.py" "${srcdir}/doc/sphinx" man | grep "\.3tiff$"))
  TIFF_MAN_RULES=$("$PYTHON_BIN" "${srcdir}/cmake/list-manpages.py" "${srcdir}/doc/sphinx" man | sed -e 's;$;: all-local;')
  AC_SUBST([TIFF_MAN1_GEN])
  AC_SUBST([TIFF_MAN3_GEN])
  AC_SUBST([TIFF_MAN_RULES])
  AM_SUBST_NOTMAKE([TIFF_MAN_RULES])
  AC_MSG_RESULT([done])
fi

if test -d "${srcdir}/doc/sphinx/man-prebuilt"; then
  AC_MSG_CHECKING([prebuilt manual pages])
  TIFF_MAN1_PREBUILT=$(echo $(cd "${srcdir}/doc/sphinx" && ls -1 man-prebuilt/*.1))
  TIFF_MAN3_PREBUILT=$(echo $(cd "${srcdir}/doc/sphinx" && ls -1 man-prebuilt/*.3tiff))
  AC_SUBST([TIFF_MAN1_PREBUILT])
  AC_SUBST([TIFF_MAN3_PREBUILT])
  AC_MSG_RESULT([done])
fi

dnl ---------------------------------------------------------------------------
dnl Compiler warning flags (GCC and Clang); see cmake/CompilerChecks.cmake,
dnl and keep the flag lists the same as there.  Each flag is used only if the
dnl compiler supports it.  The flags are checked here, while CFLAGS has no
dnl -Werror, but added to CFLAGS only at the end, so that they do not affect
dnl the other checks.
dnl ---------------------------------------------------------------------------

dnl TIFF_ARG_ENABLE_YESNO(OPTION, HELP-STRING, VARIABLE): a yes/no option,
dnl default no.
m4_define([TIFF_ARG_ENABLE_YESNO],
[AC_ARG_ENABLE([$1], [AS_HELP_STRING([--enable-$1], [$2 (default is disabled)])],
	      [$3=$enableval], [$3=no])
case "$$3" in
  yes|no) ;;
  *) AC_MSG_ERROR([invalid value '$$3' for --enable-$1 (use yes or no)]) ;;
esac])

dnl These are annoyingly verbose, produce false positives or don't work
dnl nicely with all supported compiler versions, so are disabled unless
dnl explicitly enabled.  They are expected to be clean for CI builds when
dnl combined with --enable-fatal-warnings.
TIFF_ARG_ENABLE_YESNO([extra-warnings], [enable extra compiler warnings],
		      [enable_extra_warnings])
dnl Not used in CI builds: they warn erroneously or are broken on some
dnl platforms, so cannot be combined with --enable-fatal-warnings.
TIFF_ARG_ENABLE_YESNO([broken-warnings],
		      [enable compiler warnings which will warn erroneously or are broken on some platforms],
		      [enable_broken_warnings])
TIFF_ARG_ENABLE_YESNO([fatal-warnings], [make compiler warnings errors],
		      [enable_fatal_warnings])
dnl -Wc++-compat: C++ keywords used as identifiers, and (GCC only) some
dnl implicit enum and int conversions.
TIFF_ARG_ENABLE_YESNO([cxx-compat-warnings],
		      [enable C++ compatibility warnings for C code],
		      [enable_cxx_compat_warnings])

tiff_warning_cflags=
tiff_cxx_warnings=
if test "$GCC" = "yes"; then
  TIFF_CHECK_CC_FLAGS([-Wall -Winline -Wformat-security -Wpointer-arith \
    -Wdisabled-optimization -Wno-unknown-pragmas -fstrict-aliasing],
    [tiff_warning_cflags])
  if test "$enable_extra_warnings" = "yes"; then
    dnl Clang only: -Wcomma -Wunreachable-code-break -Wused-but-marked-unused
    dnl -Wextra-semi-stmt.  GCC only: the stricter levels of the warnings
    dnl before them, and of -Wuse-after-free from -Wall (level 5 of
    dnl -Wimplicit-fallthrough accepts only the attribute, TIFF_FALLTHROUGH,
    dnl not a comment; -Wformat-truncation=2 is not used, as it assumes a
    dnl float printed with %f can need over 300 characters; level 2 of
    dnl -Wstrict-aliasing also reports a cast of an object's address to
    dnl another pointer type that is then dereferenced), -Wstack-usage
    dnl (also counting alloca() and variable-length arrays), and
    dnl -Wcast-align=strict (GCC otherwise warns only for strict-alignment
    dnl targets).
    TIFF_CHECK_CC_FLAGS([-pedantic -Wextra -Wformat -Wformat-overflow \
      -Wformat-nonliteral -Wformat-signedness -Wformat-truncation \
      -Wnull-dereference -Wshadow -Wstrict-prototypes -Wmissing-prototypes \
      -Wswitch-default -Wswitch-enum -Wwrite-strings -Wc99-c11-compat \
      -Wconversion -Wsign-conversion -Warith-conversion -Wdouble-promotion \
      -Wfloat-conversion -Wfloat-equal -Wuninitialized \
      -Wduplicated-branches -Wduplicated-cond -Wunused-parameter \
      -Wmissing-declarations -Wredundant-decls -Wsizeof-array-div \
      -Wsizeof-pointer-div -Wsizeof-pointer-memaccess -Wlogical-op \
      -Wlogical-not-parentheses -Wno-int-to-pointer-cast -Wdangling-else \
      -Wunreachable-code -Wbool-operation -Wmissing-include-dirs \
      -Wunused-local-typedefs -Wmisleading-indentation -Wunused-macros \
      -Wundef -Wold-style-definition -Wnested-externs -Wjump-misses-init \
      -Wvla -Warray-bounds=3 -Wstringop-overflow=4 -Walloc-zero \
      -Wtrampolines -Wformat=2 -Wshift-overflow=2 -Wshift-sign-overflow \
      -Wconditional-uninitialized -Wloop-analysis -Wassign-enum \
      -Wtautological-constant-in-range-compare -Walloca \
      -Wframe-larger-than=65536 -Wflex-array-member-not-at-end \
      -Wimplicit-fallthrough -Wpacked -Winvalid-utf8 -Wmissing-noreturn \
      -Wmissing-variable-declarations \
      -Wcomma -Wunreachable-code-break -Wused-but-marked-unused \
      -Wextra-semi-stmt \
      -Wimplicit-fallthrough=5 -Wformat-overflow=2 -Wuse-after-free=3 \
      -Wunused-const-variable=2 -Wstrict-aliasing=2 -Wstack-usage=65536 \
      -Wcast-align -Wcast-align=strict -Wcast-qual],
      [tiff_warning_cflags])
  fi
  if test "$enable_broken_warnings" = "yes"; then
    TIFF_CHECK_CC_FLAGS([-Wpadded -Wunsafe-loop-optimizations],
      [tiff_warning_cflags])
  fi
  if test "$enable_cxx_compat_warnings" = "yes"; then
    TIFF_CHECK_CC_FLAGS([-Wc++-compat], [tiff_warning_cflags])
  fi

  dnl The C++ sources: the libtiffxx stream API and the unit and system
  dnl tests; see tiff_cxx_warning_flags() in cmake/CompilerChecks.cmake.
  dnl GCC before 13 reports false -Wstringop-overread warnings inside
  dnl libstdc++'s std::vector::insert when optimising.
  tiff_cxx_warnings="-Wall"
  if test "$enable_extra_warnings" = "yes"; then
    tiff_cxx_warnings="$tiff_cxx_warnings -Wextra"
  fi
  if test "$enable_fatal_warnings" = "yes"; then
    tiff_cxx_warnings="$tiff_cxx_warnings -Werror"
  fi
  if test "$HAVE_CXX" = "yes" || test "$TIFF_UNITTESTS" = "yes"; then
    AC_LANG_PUSH([C++])
    AC_MSG_CHECKING([whether $CXX is GCC older than 13])
    AC_COMPILE_IFELSE([AC_LANG_PROGRAM([], [[
#if defined(__clang__) || !defined(__GNUC__) || __GNUC__ >= 13
#error not GCC older than 13
#endif
]])], [tiff_ok=yes], [tiff_ok=no])
    AC_MSG_RESULT([$tiff_ok])
    if test "$tiff_ok" = "yes"; then
      tiff_cxx_warnings="$tiff_cxx_warnings -Wno-stringop-overread"
    fi
    AC_LANG_POP([C++])
  fi
fi
TIFF_CXX_WARNINGS="$tiff_cxx_warnings"
AC_SUBST([TIFF_CXX_WARNINGS])

dnl ---------------------------------------------------------------------------

CFLAGS="$SAVED_CFLAGS"
CXXFLAGS="$SAVED_CXXFLAGS"

dnl ---------------------------------------------------------------------------
dnl Code coverage instrumentation (GCC or Clang only).  Done after the feature
dnl checks above so that --coverage and -O0 do not affect them.  Reports are
dnl generated manually with gcovr; see the documentation.
dnl ---------------------------------------------------------------------------

AC_ARG_ENABLE([coverage],
	      AS_HELP_STRING([--enable-coverage],
			     [instrument the build for code coverage with --coverage (GCC or Clang only, default: no)]),
	      [enable_coverage=$enableval], [enable_coverage=no])

case "$enable_coverage" in
  yes)
    CFLAGS="$CFLAGS --coverage -O0"
    CXXFLAGS="$CXXFLAGS --coverage -O0"
    LDFLAGS="$LDFLAGS --coverage"
    ;;
  no) ;;
  *) AC_MSG_ERROR([invalid value '$enable_coverage' for --enable-coverage (use yes or no)]) ;;
esac

dnl ---------------------------------------------------------------------------
dnl Run-time hardening flags (GCC and Clang); see cmake/Hardening.cmake.
dnl Done after the coverage flags, so that the _FORTIFY_SOURCE check sees
dnl the final optimisation level.  Each flag is used only if it causes no
dnl warning.  Windows GNU toolchains are skipped, as their stack protector
dnl and _FORTIFY_SOURCE need libssp.
dnl ---------------------------------------------------------------------------

AC_ARG_ENABLE([hardening],
	      AS_HELP_STRING([--enable-hardening],
			     [build with run-time hardening flags, with GCC and Clang (default is disabled)]),
	      [enable_hardening=$enableval], [enable_hardening=no])
AC_ARG_WITH([hardening-auto-var-init],
	    AS_HELP_STRING([--with-hardening-auto-var-init=zero|pattern|uninitialized],
			   [initialise automatic variables when hardening (default: zero)]),
	    [], [with_hardening_auto_var_init=zero])

case "$enable_hardening" in
  yes|no) ;;
  *) AC_MSG_ERROR([invalid value '$enable_hardening' for --enable-hardening (use yes or no)]) ;;
esac
case "$with_hardening_auto_var_init" in
  zero|pattern|uninitialized) ;;
  *) AC_MSG_ERROR([invalid value '$with_hardening_auto_var_init' for --with-hardening-auto-var-init (use zero, pattern or uninitialized)]) ;;
esac

tiff_hardening_flags=
case "$host_os" in
  mingw* | cygwin* | msys*) tiff_hardening_host=no ;;
  *) tiff_hardening_host=yes ;;
esac
if test "$enable_hardening" = "yes" && test "$GCC" = "yes" && \
   test "$tiff_hardening_host" = "yes"; then
  dnl Stack canaries and probing of large stack allocations; control-flow
  dnl protection (CET on x86, PAC and BTI on AArch64, each rejected on the
  dnl other); initialised automatic variables; and only [] arrays as
  dnl flexible array members, so that bounds checks apply to [0] and [1].
  dnl Branch protection is not used on Apple platforms, where C++
  dnl exceptions cannot unwind through functions built with it (and the
  dnl arm64 ABI does not use pointer authentication; arm64e does).
  tiff_compile_flags="-fstack-protector-strong -fstack-clash-protection -fcf-protection=full -fstrict-flex-arrays=3"
  case "$host_os" in
    darwin*) ;;
    *) tiff_compile_flags="$tiff_compile_flags -mbranch-protection=standard" ;;
  esac
  if test "$with_hardening_auto_var_init" != "uninitialized"; then
    tiff_compile_flags="$tiff_compile_flags -ftrivial-auto-var-init=$with_hardening_auto_var_init"
  fi
  for tiff_flag in $tiff_compile_flags; do
    AC_MSG_CHECKING([whether $CC accepts $tiff_flag])
    tiff_save_CFLAGS="$CFLAGS"
    CFLAGS="$CFLAGS -Werror $tiff_flag"
    AC_COMPILE_IFELSE([AC_LANG_PROGRAM([], [])], [tiff_ok=yes], [tiff_ok=no])
    CFLAGS="$tiff_save_CFLAGS"
    AC_MSG_RESULT([$tiff_ok])
    if test "$tiff_ok" = "yes"; then
      CFLAGS="$CFLAGS $tiff_flag"
      tiff_hardening_flags="$tiff_hardening_flags $tiff_flag"
    fi
    if test "$tiff_cxx_used" = "yes"; then
      AC_LANG_PUSH([C++])
      AC_MSG_CHECKING([whether $CXX accepts $tiff_flag])
      tiff_save_CXXFLAGS="$CXXFLAGS"
      CXXFLAGS="$CXXFLAGS -Werror $tiff_flag"
      AC_COMPILE_IFELSE([AC_LANG_PROGRAM([], [])], [tiff_ok=yes], [tiff_ok=no])
      CXXFLAGS="$tiff_save_CXXFLAGS"
      AC_MSG_RESULT([$tiff_ok])
      if test "$tiff_ok" = "yes"; then
        CXXFLAGS="$CXXFLAGS $tiff_flag"
      fi
      AC_LANG_POP([C++])
    fi
  done

  dnl Warn where the stricter flexible array members disable a bounds
  dnl check.  This needs -fstrict-flex-arrays, so it is checked here rather
  dnl than with the other extra warnings.
  case " $tiff_hardening_flags " in
    *" -fstrict-flex-arrays=3 "*)
      if test "$enable_extra_warnings" = "yes"; then
        AC_MSG_CHECKING([whether $CC accepts -Wstrict-flex-arrays])
        tiff_save_CFLAGS="$CFLAGS"
        CFLAGS="$CFLAGS -Werror -Wstrict-flex-arrays"
        AC_COMPILE_IFELSE([AC_LANG_PROGRAM([], [])], [tiff_ok=yes], [tiff_ok=no])
        CFLAGS="$tiff_save_CFLAGS"
        AC_MSG_RESULT([$tiff_ok])
        if test "$tiff_ok" = "yes"; then
          tiff_warning_cflags="$tiff_warning_cflags -Wstrict-flex-arrays"
        fi
      fi
      ;;
  esac

  dnl The C library's checks of memcpy() and similar calls against known
  dnl object sizes.  They need optimisation: the C library warns without
  dnl it, so the check fails unless CFLAGS optimises.  Any level that the
  dnl compiler or CPPFLAGS already set is replaced.  The check calls the
  dnl fortified functions with the project's warning flags, as some C
  dnl libraries' fortified macros cause warnings with some flags: FreeBSD's,
  dnl for example, with -Wc++-compat (--enable-cxx-compat-warnings).
  dnl -Wunused-macros is not used, as the test program's own macros (from
  dnl confdefs.h) are unused; and the program is written in full, as the
  dnl body that AC_LANG_PROGRAM adds causes -Wextra-semi-stmt warnings.
  AC_MSG_CHECKING([whether _FORTIFY_SOURCE=3 can be used])
  tiff_save_CFLAGS="$CFLAGS"
  CFLAGS="$CFLAGS $tiff_warning_cflags -Wno-unused-macros -Werror -U_FORTIFY_SOURCE -D_FORTIFY_SOURCE=3"
  AC_COMPILE_IFELSE([AC_LANG_SOURCE([[#include <stdio.h>
#include <string.h>
int main(void)
{
    char b[16];
    strcpy(b, "x");
    memcpy(b + 1, "yz", 2);
    snprintf(b + 3, sizeof(b) - 3, "%d", 1);
    return b[0];
}]])],
    [tiff_ok=yes], [tiff_ok=no])
  CFLAGS="$tiff_save_CFLAGS"
  AC_MSG_RESULT([$tiff_ok])
  if test "$tiff_ok" = "yes"; then
    CPPFLAGS="$CPPFLAGS -U_FORTIFY_SOURCE -D_FORTIFY_SOURCE=3"
    tiff_hardening_flags="$tiff_hardening_flags -D_FORTIFY_SOURCE=3"
  fi

  dnl Bounds and precondition checks in the C++ standard library (libstdc++
  dnl and libc++); neither changes the ABI.
  if test "$tiff_cxx_used" = "yes"; then
    CXXFLAGS="$CXXFLAGS -D_GLIBCXX_ASSERTIONS"
    case "$CPPFLAGS $CXXFLAGS" in
      *_LIBCPP_HARDENING_MODE*) ;;
      *) CXXFLAGS="$CXXFLAGS -D_LIBCPP_HARDENING_MODE=_LIBCPP_HARDENING_MODE_EXTENSIVE" ;;
    esac
  fi

  dnl Read-only relocations bound at load time, and a non-executable stack
  dnl (ELF linkers).
  for tiff_flag in -Wl,-z,relro -Wl,-z,now -Wl,-z,noexecstack; do
    AC_MSG_CHECKING([whether the linker accepts $tiff_flag])
    tiff_save_LDFLAGS="$LDFLAGS"
    LDFLAGS="$LDFLAGS -Werror $tiff_flag"
    AC_LINK_IFELSE([AC_LANG_PROGRAM([], [])], [tiff_ok=yes], [tiff_ok=no])
    LDFLAGS="$tiff_save_LDFLAGS"
    AC_MSG_RESULT([$tiff_ok])
    if test "$tiff_ok" = "yes"; then
      LDFLAGS="$LDFLAGS $tiff_flag"
      tiff_hardening_flags="$tiff_hardening_flags $tiff_flag"
    fi
  done
fi
if test -n "$tiff_hardening_flags"; then
  tiff_hardening_summary=$(echo $tiff_hardening_flags)
elif test "$enable_hardening" = "yes"; then
  tiff_hardening_summary="none supported"
else
  tiff_hardening_summary="disabled"
fi

dnl ---------------------------------------------------------------------------
dnl Add the compiler warning flags checked above, now that all of the
dnl compilation checks are done.
dnl ---------------------------------------------------------------------------

if test "$enable_fatal_warnings" = "yes" && test "$GCC" = "yes"; then
  tiff_warning_cflags="$tiff_warning_cflags -Werror"
fi
CFLAGS="$CFLAGS$tiff_warning_cflags"

AC_SUBST(LIBDIR)

AC_CONFIG_HEADERS([config/config.h libtiff/tif_config.h libtiff/tiffconf.h port/libport_config.h])

AC_CONFIG_FILES([Makefile \
		 build/Makefile \
		 contrib/Makefile \
		 contrib/addtiffo/Makefile \
		 contrib/dbs/Makefile \
		 contrib/dbs/xtiff/Makefile \
		 contrib/iptcutil/Makefile \
		 contrib/mfs/Makefile \
		 contrib/pds/Makefile \
		 contrib/ras/Makefile \
		 contrib/stream/Makefile \
		 contrib/tags/Makefile \
		 contrib/win_dib/Makefile \
		 doc/Makefile \
		 doc/sphinx/Makefile \
		 libtiff-4.pc \
		 libtiff/Makefile \
		 libtiff/tiffvers.h \
		 port/Makefile \
		 test/Makefile \
		 test/unit/Makefile \
		 test/system/Makefile \
		 tools/Makefile])
AC_OUTPUT

dnl ---------------------------------------------------------------------------
dnl Display configuration status
dnl ---------------------------------------------------------------------------

LOC_MSG()
LOC_MSG([Libtiff is now configured for ${host}])
LOC_MSG()
LOC_MSG([  Libtiff build version:              ${LIBTIFF_VERSION}])
LOC_MSG([  Libtiff library version:            ${LIBTIFF_VERSION_INFO}])
LOC_MSG([  Libtiff release date:               ${LIBTIFF_RELEASE_DATE}])
LOC_MSG()
LOC_MSG([  Installation directory:             ${prefix}])
LOC_MSG([  Documentation directory:            ${LIBTIFF_DOCDIR}])
LOC_MSG([  C compiler:                         ${CC} ${CFLAGS}])
LOC_MSG([  C++ compiler:                       ${CXX} ${CXXFLAGS}])
LOC_MSG([  Build tools:                        ${TIFF_TOOLS}])
LOC_MSG([  Build tests:                        ${TIFF_TESTS}])
LOC_MSG([  Build contrib:                      ${TIFF_CONTRIB}])
LOC_MSG([  Build docs:                         ${TIFF_DOCS}])
LOC_MSG([  Build deprecated features:          ${enable_deprecated}])
LOC_MSG([  Enable counted_by annotations:      ${enable_counted_by}])
LOC_MSG([  Enable runtime linker paths:        ${HAVE_RPATH}])
LOC_MSG([  Enable linker symbol versioning:    ${have_ld_version_script}])
LOC_MSG([  Hardening flags:                    ${tiff_hardening_summary}])
LOC_MSG([  Extra compiler warnings:            ${enable_extra_warnings}])
LOC_MSG([  Broken compiler warnings:           ${enable_broken_warnings}])
LOC_MSG([  Fatal compiler warnings:            ${enable_fatal_warnings}])
LOC_MSG([  C++ compatibility warnings:         ${enable_cxx_compat_warnings}])
LOC_MSG([  Support Microsoft Document Imaging: ${HAVE_MDI}])
LOC_MSG([  Use Win32 IO:                       ${win32_io_ok}])
LOC_MSG()
LOC_MSG([ Support for internal codecs:])
LOC_MSG([  CCITT Group 3 & 4 algorithms:       ${HAVE_CCITT}])
LOC_MSG([  Macintosh PackBits algorithm:       ${HAVE_PACKBITS}])
LOC_MSG([  LZW algorithm:                      ${HAVE_LZW}])
LOC_MSG([  ThunderScan 4-bit RLE algorithm:    ${HAVE_THUNDER}])
LOC_MSG([  NeXT 2-bit RLE algorithm:           ${HAVE_NEXT}])
LOC_MSG([  LogLuv high dynamic range encoding: ${HAVE_LOGLUV}])
LOC_MSG()
LOC_MSG([ Support for external codecs:])
LOC_MSG([  ZLIB support:                       ${HAVE_ZLIB}])
LOC_MSG([  libdeflate support:                 ${HAVE_LIBDEFLATE}])
LOC_MSG([  Pixar log-format algorithm:         ${HAVE_PIXARLOG}])
LOC_MSG([  JPEG support:                       ${HAVE_JPEG}])
LOC_MSG([  Old JPEG support:                   ${HAVE_OJPEG}])
if test "$HAVE_JPEGTURBO_DUAL_MODE_8_12" = "yes"; then
    LOC_MSG([  JPEG 8/12 bit dual mode:            ${HAVE_JPEGTURBO_DUAL_MODE_8_12} (libjpeg turbo >= 3.0 dual mode)])
else
    LOC_MSG([  JPEG 8/12 bit dual mode:            ${HAVE_JPEG12}])
fi
if test "$HAVE_JPEGTURBO_LOSSLESS_16" = "yes"; then
    LOC_MSG([  JPEG 16 bit lossless:               yes (libjpeg turbo >= 3.0)])
else
    LOC_MSG([  JPEG 16 bit lossless:               no (requires libjpeg turbo >= 3.0)])
fi
LOC_MSG([  ISO JBIG support:                   ${HAVE_JBIG}])
LOC_MSG([  LERC support:                       ${HAVE_LERC}])
LOC_MSG([  LZMA2 support:                      ${HAVE_LZMA}])
LOC_MSG([  ZSTD support:                       ${HAVE_ZSTD}])
LOC_MSG([  WEBP support:                       ${HAVE_WEBP}])
LOC_MSG()
LOC_MSG([  C++ support:                        ${HAVE_CXX}])
LOC_MSG([  Unit tests (Google Test):           ${TIFF_UNITTESTS}])
LOC_MSG([  Code coverage instrumentation:      ${enable_coverage}])
LOC_MSG()
dnl LOC_MSG([  X Athena Widgets support:           ${HAVE_XAW}])
LOC_MSG([  OpenGL support:                     ${HAVE_OPENGL}])
LOC_MSG()

