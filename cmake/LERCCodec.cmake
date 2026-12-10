# Checks for LERC codec support
#
# Copyright © 2021 Antonio Valentino <antonio.valentino@tiscali.it>
# Written by Antonio Valentino <antonio.valentino@tiscali.it>
#
# Permission to use, copy, modify, distribute, and sell this software and
# its documentation for any purpose is hereby granted without fee, provided
# that (i) the above copyright notices and this permission notice appear in
# all copies of the software and related documentation, and (ii) the names of
# Sam Leffler and Silicon Graphics may not be used in any advertising or
# publicity relating to the software without the specific, prior written
# permission of Sam Leffler and Silicon Graphics.
#
# THE SOFTWARE IS PROVIDED "AS-IS" AND WITHOUT WARRANTY OF ANY KIND,
# EXPRESS, IMPLIED OR OTHERWISE, INCLUDING WITHOUT LIMITATION, ANY
# WARRANTY OF MERCHANTABILITY OR FITNESS FOR A PARTICULAR PURPOSE.
#
# IN NO EVENT SHALL SAM LEFFLER OR SILICON GRAPHICS BE LIABLE FOR
# ANY SPECIAL, INCIDENTAL, INDIRECT OR CONSEQUENTIAL DAMAGES OF ANY KIND,
# OR ANY DAMAGES WHATSOEVER RESULTING FROM LOSS OF USE, DATA OR PROFITS,
# WHETHER OR NOT ADVISED OF THE POSSIBILITY OF DAMAGE, AND ON ANY THEORY OF
# LIABILITY, ARISING OUT OF OR IN CONNECTION WITH THE USE OR PERFORMANCE
# OF THIS SOFTWARE.


# libLerc
set(LERC_SUPPORT FALSE)
set(LERC_STATIC FALSE)
# libLerc is only usable with zlib, so when unset it is searched for
# only if zlib support is enabled.
if((NOT DEFINED lerc AND ZIP_SUPPORT) OR lerc)
    find_package(LERC)
endif()
set(LERC_DEFAULT FALSE)
if(LERC_FOUND AND ZIP_SUPPORT)
    set(LERC_DEFAULT TRUE)
endif()
option(lerc "use libLerc (required for LERC compression)" ${LERC_DEFAULT})
unset(LERC_DEFAULT)
if(lerc AND NOT LERC_FOUND)
    message(FATAL_ERROR "LERC support requested but libLerc was not found; "
        "set LERC_ROOT or CMAKE_PREFIX_PATH to its installation prefix, "
        "or configure with -Dlerc=OFF")
endif()
if(lerc AND NOT ZIP_SUPPORT)
    message(FATAL_ERROR "LERC support requested but it requires zlib "
        "support, which is not enabled; enable zlib, or configure with "
        "-Dlerc=OFF")
endif()
if (lerc AND LERC_FOUND AND ZIP_SUPPORT)
    set(LERC_SUPPORT TRUE)
    # A static libLerc needs the C++ linker (see FindLERC.cmake).
    if(LERC_IS_STATIC_ARCHIVE)
        if(NOT CMAKE_CXX_COMPILER)
            message(FATAL_ERROR "libLerc (${LERC_LIBRARY}) is a static C++ "
                "library and needs a C++ compiler to link; set "
                "CMAKE_CXX_COMPILER, or configure with -Dlerc=OFF")
        endif()
        enable_language(CXX)
    endif()
    # Lerc_c_api.h uses LERC_STATIC to declare the functions without
    # dllimport on Windows: needed for a static libLerc.  It is also
    # assumed that a static libtiff uses a static libLerc (a static .lib
    # cannot be told from an import library by its name).
    if(LERC_IS_STATIC_ARCHIVE OR NOT BUILD_SHARED_LIBS)
        set(LERC_STATIC TRUE)
    endif()
endif()
