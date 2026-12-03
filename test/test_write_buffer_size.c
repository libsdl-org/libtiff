/*
 * Copyright (c) 2026, Vivek Kumar
 *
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

/*
 * Caller-supplied raw data buffers for TIFFWriteBufferSetup().
 *
 * TIFFWriteBufferSetup() refuses a size of zero or less, other than -1 (the
 * library default). LZW refuses a buffer of fewer than 5 bytes when it starts
 * a strip, and the refused write must not touch memory past the buffer. LZW
 * with 5 bytes or more, and ZIP with a 1-byte buffer, give the same file as
 * the library default buffer.
 */

#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "tiffio.h"

#define WIDTH 4096
#define LENGTH 16
#define GUARD 16
#define TESTFILE "test_write_buffer_size.tif"
#define REFFILE "test_write_buffer_size_ref.tif"

static unsigned char image[WIDTH * LENGTH];

static void fill_image(void)
{
    uint32_t x = 12345u;
    size_t i;

    for (i = 0; i < sizeof(image); i++)
    {
        x = x * 1103515245u + 12345u;
        image[i] = (unsigned char)(x >> 16);
    }
}

/*
 * Write the test image with the given compression. With use_default set, the
 * library allocates the raw buffer. Otherwise a buffer of bufsize bytes is
 * passed to TIFFWriteBufferSetup(), followed by GUARD bytes that must still
 * hold their fill value after the file is closed. *guard_ok is cleared if
 * they do not. Returns 1 if every call succeeded, 0 otherwise.
 */
static int write_image(const char *path, uint16_t compression, int use_default,
                       tmsize_t bufsize, int *guard_ok)
{
    TIFF *tif;
    unsigned char *raw = NULL;
    uint32_t row;
    int ok = 1;
    size_t i;

    *guard_ok = 1;
    tif = TIFFOpen(path, "w");
    if (!tif)
    {
        return 0;
    }

    TIFFSetField(tif, TIFFTAG_IMAGEWIDTH, (uint32_t)WIDTH);
    TIFFSetField(tif, TIFFTAG_IMAGELENGTH, (uint32_t)LENGTH);
    TIFFSetField(tif, TIFFTAG_SAMPLESPERPIXEL, (uint16_t)1);
    TIFFSetField(tif, TIFFTAG_BITSPERSAMPLE, (uint16_t)8);
    TIFFSetField(tif, TIFFTAG_PHOTOMETRIC, PHOTOMETRIC_MINISBLACK);
    TIFFSetField(tif, TIFFTAG_PLANARCONFIG, PLANARCONFIG_CONTIG);
    TIFFSetField(tif, TIFFTAG_ROWSPERSTRIP, (uint32_t)LENGTH);
    TIFFSetField(tif, TIFFTAG_COMPRESSION, compression);

    if (!use_default)
    {
        raw = (unsigned char *)malloc((size_t)bufsize + GUARD);
        if (!raw)
        {
            TIFFClose(tif);
            return 0;
        }
        memset(raw + bufsize, 0xA5, GUARD);
        if (!TIFFWriteBufferSetup(tif, raw, bufsize))
        {
            ok = 0;
        }
    }

    for (row = 0; ok && row < LENGTH; row++)
    {
        if (TIFFWriteScanline(tif, image + (size_t)row * WIDTH, row, 0) < 0)
        {
            ok = 0;
        }
    }
    TIFFClose(tif);

    if (raw)
    {
        for (i = 0; i < GUARD; i++)
        {
            if (raw[(size_t)bufsize + i] != 0xA5)
            {
                *guard_ok = 0;
            }
        }
        free(raw);
    }
    return ok;
}

static int same_file(const char *a, const char *b)
{
    FILE *fa = fopen(a, "rb");
    FILE *fb = fopen(b, "rb");
    unsigned char ba[4096], bb[4096];
    size_t na, nb;
    int same = fa && fb;

    while (same)
    {
        na = fread(ba, 1, sizeof(ba), fa);
        nb = fread(bb, 1, sizeof(bb), fb);
        if (na != nb || memcmp(ba, bb, na) != 0)
        {
            same = 0;
        }
        if (na == 0)
        {
            break;
        }
    }
    if (fa)
    {
        fclose(fa);
    }
    if (fb)
    {
        fclose(fb);
    }
    return same;
}

static int check_refused_setup(tmsize_t bad)
{
    TIFF *tif = TIFFOpen(TESTFILE, "w");
    unsigned char buf[16];
    int rc;

    if (!tif)
    {
        return 0;
    }
    rc = TIFFWriteBufferSetup(tif, buf, bad);
    TIFFClose(tif);
    if (rc)
    {
        fprintf(stderr, "TIFFWriteBufferSetup accepted size %ld\n", (long)bad);
        return 0;
    }
    return 1;
}

static int check_lzw_small(tmsize_t size)
{
    int guard_ok;
    int ok = write_image(TESTFILE, COMPRESSION_LZW, 0, size, &guard_ok);

    if (ok || !guard_ok)
    {
        fprintf(stderr,
                "LZW with a %ld byte raw buffer: write ok %d, guard intact %d"
                " (expected a refused write and an intact guard)\n",
                (long)size, ok, guard_ok);
        return 0;
    }
    return 1;
}

static int check_matches_default(uint16_t compression, const char *refname,
                                 tmsize_t size)
{
    int guard_ok;
    int ok;

    ok = write_image(REFFILE, compression, 1, 0, &guard_ok);
    if (!ok || !write_image(TESTFILE, compression, 0, size, &guard_ok) ||
        !guard_ok || !same_file(TESTFILE, REFFILE))
    {
        fprintf(stderr,
                "%s with a %ld byte raw buffer: write or file differs from the"
                " default buffer output\n",
                refname, (long)size);
        return 0;
    }
    return 1;
}

int main(void)
{
    static const tmsize_t bad_sizes[] = {0, -2};
    static const tmsize_t small_lzw[] = {1, 2, 3, 4};
    static const tmsize_t ok_lzw[] = {5, 8, 4096};
    int fails = 0;
    size_t i;

    fill_image();

    for (i = 0; i < sizeof(bad_sizes) / sizeof(bad_sizes[0]); i++)
    {
        if (!check_refused_setup(bad_sizes[i]))
        {
            fails++;
        }
    }
    /* The LZW cases need the LZW codec; skip them in builds without it. */
    if (TIFFIsCODECConfigured(COMPRESSION_LZW))
    {
        for (i = 0; i < sizeof(small_lzw) / sizeof(small_lzw[0]); i++)
        {
            if (!check_lzw_small(small_lzw[i]))
            {
                fails++;
            }
        }
        for (i = 0; i < sizeof(ok_lzw) / sizeof(ok_lzw[0]); i++)
        {
            if (!check_matches_default(COMPRESSION_LZW, "LZW", ok_lzw[i]))
            {
                fails++;
            }
        }
    }
    /* The ZIP case needs the Deflate codec; skip it in builds without zlib or
     * libdeflate. */
    if (TIFFIsCODECConfigured(COMPRESSION_ADOBE_DEFLATE) &&
        !check_matches_default(COMPRESSION_ADOBE_DEFLATE, "ZIP", 1))
    {
        fails++;
    }

    remove(TESTFILE);
    remove(REFFILE);
    return fails ? 1 : 0;
}
