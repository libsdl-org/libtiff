/*
 * Permission to use, copy, modify, distribute, and sell this software and
 * its documentation for any purpose is hereby granted without fee, provided
 * that (i) the above copyright notices and this permission notice appear in
 * all copies of the software and related documentation, and (ii) the names of
 * Sam Leffler and Silicon Graphics may not be used in any advertising or
 * publicity relating to the software without the specific, prior written
 * permission of Sam Leffler and Silicon Graphics.
 *
 * THE SOFTWARE IS PROVIDED "AS-IS" AND WITHOUT WARRANTY OF ANY KIND,
 * EXPRESS, IMPLIED OR OTHERWISE, INCLUDING WITHOUT LIMITATION, ANY
 * WARRANTY OF MERCHANTABILITY OR FITNESS FOR A PARTICULAR PURPOSE.
 *
 * IN NO EVENT SHALL SAM LEFFLER OR SILICON GRAPHICS BE LIABLE FOR
 * ANY SPECIAL, INCIDENTAL, INDIRECT OR CONSEQUENTIAL DAMAGES OF ANY KIND,
 * OR ANY DAMAGES WHATSOEVER RESULTING FROM LOSS OF USE, DATA OR PROFITS,
 * WHETHER OR NOT ADVISED OF THE POSSIBILITY OF DAMAGE, AND ON ANY THEORY OF
 * LIABILITY, ARISING OUT OF OR IN CONNECTION WITH THE USE OR PERFORMANCE
 * OF THIS SOFTWARE.
 */

/* Tests of _TIFFParseUInt32(), the private parser used for the
 * LIBTIFF_STRILE_ARRAY_MAX_RESIZE_COUNT and
 * LIBTIFF_JPEG_MAX_ALLOWED_SCAN_NUMBER environment variables. Invalid,
 * negative and out-of-range input must give the default value. */
#include "tiffiop.h"

#include <limits.h>
#include <stdio.h>

static int nFailures = 0;

static void check(const char *str, uint32_t max_value, uint32_t expected)
{
    const uint32_t got = _TIFFParseUInt32(str, 7, max_value);
    if (got != expected)
    {
        fprintf(stderr,
                "_TIFFParseUInt32(\"%s\", 7, %u): got %u, expected %u\n",
                str ? str : "(null)", (unsigned)max_value, (unsigned)got,
                (unsigned)expected);
        nFailures++;
    }
}

int main(void)
{
    /* Valid input. */
    check("0", UINT32_MAX, 0);
    check("100", UINT32_MAX, 100);
    check("  \t42", UINT32_MAX, 42);
    check("+42", UINT32_MAX, 42);
    check("0042", UINT32_MAX, 42);
    check("4294967295", UINT32_MAX, UINT32_MAX);
    check("2147483647", INT_MAX, INT_MAX);
    check("5", 5, 5);

    /* Missing or malformed input. */
    check(NULL, UINT32_MAX, 7);
    check("", UINT32_MAX, 7);
    check("   ", UINT32_MAX, 7);
    check("+", UINT32_MAX, 7);
    check("10x", UINT32_MAX, 7);
    check("10 ", UINT32_MAX, 7);
    check("0x10", UINT32_MAX, 7);

    /* Negative input, which strtoul() would wrap. */
    check("-0", UINT32_MAX, 7);
    check("-1", UINT32_MAX, 7);
    check(" -1", UINT32_MAX, 7);
    check("-4294967295", UINT32_MAX, 7);
    check("-18446744073709551615", UINT32_MAX, 7);
    check("-18446744071562067969", INT_MAX, 7);

    /* Out of range. */
    check("4294967296", UINT32_MAX, 7);
    check("18446744073709551617", UINT32_MAX, 7);
    check("2147483648", INT_MAX, 7);
    check("6", 5, 7);
    check("1", 0, 7);

    return nFailures == 0 ? 0 : 1;
}
