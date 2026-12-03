/*
 * Copyright (c) 2026, Roger Leigh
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
 * TIFF Library
 *
 * Check that the CCITT decoders zero the unused low bits of the last byte
 * of each row when the image width is not a multiple of eight.
 *
 * A small bilevel image is written with each of CCITT RLE, Group 3 1D,
 * Group 3 2D and Group 4 compression, and its strip is decoded with
 * TIFFReadEncodedStrip() into buffers prefilled with 0x00 and 0xFF. Both
 * results must equal the source image, whose padding bits are zero.
 *
 * CCITT RLEW is not covered: its decoder does not round-trip the output of
 * the encoder (issue #989).
 */

#include "tif_config.h"

#include <stdint.h>
#include <stdio.h>
#include <string.h>
#ifdef HAVE_UNISTD_H
#include <unistd.h>
#endif

#include "tiffio.h"

#define FILENAME "test_fax3_padding_bits.tif"
#define HEIGHT 4
#define MAXROW 8 /* bytes per row for the widest image */

static int check(uint16_t compression, uint32_t g3opts, uint32_t width)
{
    unsigned char src[HEIGHT * MAXROW], out[HEIGHT * MAXROW];
    const size_t rowbytes = (width + 7) / 8;
    const tmsize_t size = (tmsize_t)(HEIGHT * rowbytes);
    int fill;
    TIFF *tif;

    /* A pattern that changes from row to row; padding bits stay zero. */
    memset(src, 0, sizeof(src));
    for (uint32_t y = 0; y < HEIGHT; y++)
    {
        for (uint32_t x = 0; x < width; x++)
        {
            if ((x * 7 + y * 3) % 11 < 5)
            {
                src[y * rowbytes + x / 8] |= (unsigned char)(0x80U >> (x & 7));
            }
        }
    }

    tif = TIFFOpen(FILENAME, "w");
    if (!tif)
    {
        return 1;
    }
    TIFFSetField(tif, TIFFTAG_IMAGEWIDTH, width);
    TIFFSetField(tif, TIFFTAG_IMAGELENGTH, HEIGHT);
    TIFFSetField(tif, TIFFTAG_BITSPERSAMPLE, 1);
    TIFFSetField(tif, TIFFTAG_SAMPLESPERPIXEL, 1);
    TIFFSetField(tif, TIFFTAG_PHOTOMETRIC, PHOTOMETRIC_MINISWHITE);
    TIFFSetField(tif, TIFFTAG_ROWSPERSTRIP, HEIGHT);
    TIFFSetField(tif, TIFFTAG_COMPRESSION, compression);
    if (compression == COMPRESSION_CCITTFAX3)
    {
        TIFFSetField(tif, TIFFTAG_GROUP3OPTIONS, g3opts);
    }
    if (TIFFWriteEncodedStrip(tif, 0, src, size) != size)
    {
        TIFFClose(tif);
        return 1;
    }
    TIFFClose(tif);

    tif = TIFFOpen(FILENAME, "r");
    if (!tif)
    {
        return 1;
    }
    for (fill = 0x00; fill <= 0xFF; fill += 0xFF)
    {
        memset(out, fill, sizeof(out));
        if (TIFFReadEncodedStrip(tif, 0, out, size) != size ||
            memcmp(out, src, (size_t)size) != 0)
        {
            fprintf(stderr,
                    "compression %u, group3options %u, width %u: "
                    "decoded strip differs with buffer prefilled with 0x%02X\n",
                    (unsigned)compression, (unsigned)g3opts, (unsigned)width,
                    (unsigned)fill);
            TIFFClose(tif);
            return 1;
        }
    }
    TIFFClose(tif);
    return 0;
}

int main(void)
{
    static const struct
    {
        uint16_t compression;
        uint32_t g3opts;
    } codecs[] = {
        {COMPRESSION_CCITTRLE, 0},
        {COMPRESSION_CCITTFAX3, 0},
        {COMPRESSION_CCITTFAX3, GROUP3OPT_2DENCODING},
        {COMPRESSION_CCITTFAX4, 0},
    };
    static const uint32_t widths[] = {1, 13, 37, 63};
    int failures = 0;

    if (!TIFFIsCODECConfigured(COMPRESSION_CCITTFAX3))
    {
        printf("CCITT codecs not configured; skipping test\n");
        return 0;
    }

    for (size_t i = 0; i < sizeof(codecs) / sizeof(codecs[0]); i++)
    {
        for (size_t j = 0; j < sizeof(widths) / sizeof(widths[0]); j++)
        {
            failures +=
                check(codecs[i].compression, codecs[i].g3opts, widths[j]);
        }
    }

    unlink(FILENAME);
    return failures ? 1 : 0;
}
