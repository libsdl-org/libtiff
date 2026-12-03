/* Copyright (c) 2026, itsgaldoron
 *
 * Permission to use, copy, modify, distribute, and sell this software and
 * its documentation for any purpose is hereby granted without fee, provided
 * that (i) the above copyright notices and this permission notice appear in
 * all copies of the software and related documentation, and (ii) the names of
 * the author may not be used in any advertising or publicity relating to the
 * software without specific, prior written permission of the author.
 *
 * THE SOFTWARE IS PROVIDED "AS-IS" AND WITHOUT WARRANTY OF ANY KIND,
 * EXPRESS OR IMPLIED, INCLUDING BUT NOT LIMITED TO THE WARRANTIES OF
 * MERCHANTABILITY, FITNESS FOR A PARTICULAR PURPOSE AND NONINFRINGEMENT.
 * IN NO EVENT SHALL THE AUTHOR BE LIABLE FOR ANY CLAIM, DAMAGES OR OTHER
 * LIABILITY, WHETHER IN AN ACTION OF CONTRACT, TORT OR OTHERWISE, ARISING
 * FROM, OUT OF OR IN CONNECTION WITH THE SOFTWARE OR THE USE OR OTHER
 * DEALINGS IN THE SOFTWARE.
 */

/*
 * Regression test for the JBIG decoded-size gate in JBIGDecode().
 *
 * jbg_dec_getsize() reports the decoded plane size as unsigned long while
 * the destination buffer size is tmsize_t. A decoded size above
 * TIFF_TMSIZE_T_MAX must be rejected before any copy or tail-zeroing is
 * performed: narrowing it to tmsize_t first would turn it negative, bypass
 * the bounds compare and drive an out-of-bounds write into the decode
 * buffer (memset at buffer + decodedSize and/or _TIFFmemcpy of the wrapped
 * count).
 *
 * The oversize decoded size is injected by interposing jbg_dec_getsize()
 * with a weak definition; the real JBIG encode/decode path through
 * TIFFReadEncodedStrip() is exercised with only the reported decoded size
 * altered. Where the platform or linkage resolves jbg_dec_getsize() to the
 * real jbig-kit definition instead (macOS two-level namespace, PE/DLL,
 * stock static archives), the gate cannot be exercised and the test skips
 * after checking the control path.
 */

#include <stdarg.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "tiffio.h"

#define TEST_FILE "test_jbig_decoded_size.tif"
#define WIDTH 32U
#define HEIGHT 32U
/* Decoded plane size of the test image: ceil(WIDTH / 8) * HEIGHT */
#define DECODED_SIZE ((unsigned long)(WIDTH / 8) * (HEIGHT))

struct jbg_dec_state; /* opaque here: only the symbol interposition matters */

#ifdef __cplusplus
extern "C"
#endif
    unsigned long jbg_dec_getsize(const struct jbg_dec_state *s);

#if defined(__GNUC__) || defined(__clang__)
#define TIFF_TEST_WEAK __attribute__((weak))
#else
#define TIFF_TEST_WEAK
#endif

static volatile int g_interposed_calls = 0;
static volatile int g_inject_oversize = 0;

#ifdef __cplusplus
extern "C"
#endif
    TIFF_TEST_WEAK unsigned long jbg_dec_getsize(const struct jbg_dec_state *s)
{
    (void)s;
    ++g_interposed_calls;
    if (g_inject_oversize)
    {
        return (unsigned long)-1; /* larger than TIFF_TMSIZE_T_MAX */
    }
    return DECODED_SIZE;
}

static void quiet_error(const char *module, const char *fmt, va_list ap)
{
    (void)module;
    (void)fmt;
    (void)ap;
}

static void quiet_warn(const char *module, const char *fmt, va_list ap)
{
    (void)module;
    (void)fmt;
    (void)ap;
}

static int write_test_file(void)
{
    TIFF *tif = TIFFOpen(TEST_FILE, "w");
    unsigned char data[WIDTH * HEIGHT / 8];
    tmsize_t written;

    if (tif == NULL)
    {
        return 0;
    }
    if (!TIFFSetField(tif, TIFFTAG_IMAGEWIDTH, WIDTH) ||
        !TIFFSetField(tif, TIFFTAG_IMAGELENGTH, HEIGHT) ||
        !TIFFSetField(tif, TIFFTAG_BITSPERSAMPLE, 1) ||
        !TIFFSetField(tif, TIFFTAG_SAMPLESPERPIXEL, 1) ||
        !TIFFSetField(tif, TIFFTAG_PHOTOMETRIC, PHOTOMETRIC_MINISWHITE) ||
        !TIFFSetField(tif, TIFFTAG_COMPRESSION, COMPRESSION_JBIG) ||
        !TIFFSetField(tif, TIFFTAG_PLANARCONFIG, PLANARCONFIG_CONTIG) ||
        !TIFFSetField(tif, TIFFTAG_ROWSPERSTRIP, HEIGHT))
    {
        TIFFClose(tif);
        return 0;
    }
    memset(data, 0xa5, sizeof(data));
    written = TIFFWriteEncodedStrip(tif, 0, data, (tmsize_t)sizeof(data));
    TIFFClose(tif);
    return written == (tmsize_t)sizeof(data);
}

static tmsize_t read_strip(void)
{
    TIFF *tif = TIFFOpen(TEST_FILE, "r");
    unsigned char *buffer = (unsigned char *)malloc(WIDTH * HEIGHT / 8);
    tmsize_t n;

    if (tif == NULL || buffer == NULL)
    {
        free(buffer);
        if (tif != NULL)
        {
            TIFFClose(tif);
        }
        return -1;
    }
    n = TIFFReadEncodedStrip(tif, 0, buffer, (tmsize_t)(WIDTH * HEIGHT / 8));
    TIFFClose(tif);
    free(buffer);
    return n;
}

int main(void)
{
    tmsize_t control;
    tmsize_t trigger;

    TIFFSetErrorHandler(quiet_error);
    TIFFSetWarningHandler(quiet_warn);

    if (!write_test_file())
    {
        fprintf(stderr, "FAIL: cannot write JBIG test file\n");
        return 1;
    }

    /* Control: the true decoded size must decode normally. */
    g_inject_oversize = 0;
    control = read_strip();
    if (control <= 0)
    {
        fprintf(stderr, "FAIL: control decode returned %lld\n",
                (long long)control);
        remove(TEST_FILE);
        return 1;
    }

    /* The weak jbg_dec_getsize() override takes effect only where libtiff
     * resolves the symbol to this executable's definition (for example ELF
     * shared builds). On macOS two-level namespace builds, PE/DLL builds
     * and stock static jbig-kit archives the real definition wins: skip
     * with status 77 (Autotools skip; CMake SKIP_REGULAR_EXPRESSION). */
    if (g_interposed_calls == 0)
    {
        fprintf(stderr, "jbg_dec_getsize() interposition unavailable with "
                        "this linkage; size gate not exercised: skipped\n");
        remove(TEST_FILE);
        return 77;
    }

    /* Trigger: an oversize decoded size must be rejected without any
     * out-of-bounds access; an unpatched decoder accepts it and writes
     * past the destination buffer. */
    g_inject_oversize = 1;
    trigger = read_strip();
    g_inject_oversize = 0;
    if (trigger >= 0)
    {
        fprintf(stderr,
                "FAIL: oversize decoded size accepted (returned %lld)\n",
                (long long)trigger);
        remove(TEST_FILE);
        return 1;
    }

    printf("PASS: oversize decoded size rejected (%lld bytes requested)\n",
           (long long)trigger);
    /* make distcheck fails on files left in the build directory */
    remove(TEST_FILE);
    return 0;
}
