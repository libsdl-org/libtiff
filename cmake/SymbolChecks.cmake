# Checks for symbols
#
# Copyright © 2015 Open Microscopy Environment / University of Dundee
# Copyright © 2021 Roger Leigh <rleigh@codelibre.net>
# Written by Roger Leigh <rleigh@codelibre.net>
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


include(CheckSymbolExists)


# Check for getopt
check_symbol_exists(getopt "unistd.h;stdio.h" HAVE_GETOPT)
check_symbol_exists(optarg "getopt.h" HAVE_DECL_OPTARG)
if (HAVE_DECL_OPTARG)
    set(HAVE_DECL_OPTARG 1)
else()
    set(HAVE_DECL_OPTARG 0)
endif()

# Check for fseeko (and ftello), which use off_t rather than long; the
# equivalent of Autoconf AC_FUNC_FSEEKO
check_symbol_exists(fseeko "stdio.h" HAVE_FSEEKO)

# Check for mmap
check_symbol_exists(mmap "sys/mman.h" HAVE_MMAP)

# Check for setmode
check_symbol_exists(setmode "unistd.h" HAVE_SETMODE)

# Check for strerror_r, and whether it is the GNU version returning char *
# (as Autoconf's AC_FUNC_STRERROR_R).  With cxx-compat-mode the library's C
# files are compiled as C++, where g++ defines _GNU_SOURCE and glibc then
# declares the GNU version, so check in the language they are compiled in.
set(strerror_r_test_source "
#include <string.h>
int main(void)
{
    char buf[100];
    char x = *strerror_r(0, buf, sizeof buf);
    char *p = strerror_r(0, buf, sizeof buf);
    return !p || x;
}")
if(cxx-compat-mode)
    include(CheckCXXSymbolExists)
    include(CheckCXXSourceCompiles)
    check_cxx_symbol_exists(strerror_r "string.h" HAVE_STRERROR_R)
    if(HAVE_STRERROR_R)
        check_cxx_source_compiles("${strerror_r_test_source}" STRERROR_R_CHAR_P)
    endif()
else()
    include(CheckCSourceCompiles)
    check_symbol_exists(strerror_r "string.h" HAVE_STRERROR_R)
    if(HAVE_STRERROR_R)
        check_c_source_compiles("${strerror_r_test_source}" STRERROR_R_CHAR_P)
    endif()
endif()
unset(strerror_r_test_source)
