/*
 * Copyright (c) 2026, Kim Hyunsung <hyeonseong2959@gmail.com>
 *
 * Permission to use, copy, modify, distribute, and sell this software and
 * its documentation for any purpose is hereby granted without fee, provided
 * that (i) the above copyright notices and this permission notice appear in
 * all copies of the software and related documentation, and (ii) the names of
 * the author may not be used in any advertising or publicity relating to the
 * software without the specific, prior written permission of the author.
 *
 * THE SOFTWARE IS PROVIDED "AS-IS" AND WITHOUT WARRANTY OF ANY KIND,
 * EXPRESS, IMPLIED OR OTHERWISE, INCLUDING WITHOUT LIMITATION, ANY WARRANTY
 * OF MERCHANTABILITY OR FITNESS FOR A PARTICULAR PURPOSE.
 *
 * IN NO EVENT SHALL THE AUTHOR BE LIABLE FOR ANY SPECIAL, INCIDENTAL,
 * INDIRECT OR CONSEQUENTIAL DAMAGES OF ANY KIND, OR ANY DAMAGES WHATSOEVER
 * RESULTING FROM LOSS OF USE, DATA OR PROFITS, WHETHER OR NOT ADVISED OF THE
 * POSSIBILITY OF DAMAGE, AND ON ANY THEORY OF LIABILITY, ARISING OUT OF OR IN
 * CONNECTION WITH THE USE OR PERFORMANCE OF THIS SOFTWARE.
 */

/*
 * Regression test for packed YCbCr strip reads whose sampling-row byte size
 * is not divisible by the vertical subsampling factor.
 */

#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "tiffio.h"

#define TEST_FILE "test_ycbcr_rgba_strip_read_size.tif"
#define WIDTH 4U
#define HEIGHT 12U
#define ROWS_PER_STRIP 8U
#define H_SUBSAMPLING 4U
#define V_SUBSAMPLING 4U
#define SAMPLE_VALUE 0x30
#define EXPECTED_PIXEL 0xff008500U

static uint16_t current_compression;
static float reference_black_white[6] = {0.0F,   255.0F, 128.0F,
                                         255.0F, 128.0F, 255.0F};

static int set_fields(TIFF *tif, uint16_t compression)
{
    return TIFFSetField(tif, TIFFTAG_IMAGEWIDTH, WIDTH) &&
           TIFFSetField(tif, TIFFTAG_IMAGELENGTH, HEIGHT) &&
           TIFFSetField(tif, TIFFTAG_BITSPERSAMPLE, 8) &&
           TIFFSetField(tif, TIFFTAG_SAMPLESPERPIXEL, 3) &&
           TIFFSetField(tif, TIFFTAG_PLANARCONFIG, PLANARCONFIG_CONTIG) &&
           TIFFSetField(tif, TIFFTAG_PHOTOMETRIC, PHOTOMETRIC_YCBCR) &&
           TIFFSetField(tif, TIFFTAG_COMPRESSION, compression) &&
           TIFFSetField(tif, TIFFTAG_ROWSPERSTRIP, ROWS_PER_STRIP) &&
           TIFFSetField(tif, TIFFTAG_YCBCRSUBSAMPLING, H_SUBSAMPLING,
                        V_SUBSAMPLING) &&
           TIFFSetField(tif, TIFFTAG_REFERENCEBLACKWHITE,
                        reference_black_white);
}

static int write_test_file(uint16_t compression)
{
    TIFF *tif = TIFFOpen(TEST_FILE, "w");
    uint32_t row = 0;
    uint32_t strip = 0;

    if (tif == NULL || !set_fields(tif, compression))
    {
        if (tif != NULL)
        {
            TIFFClose(tif);
        }
        return 0;
    }

    while (row < HEIGHT)
    {
        const uint32_t rows =
            row + ROWS_PER_STRIP > HEIGHT ? HEIGHT - row : ROWS_PER_STRIP;
        const tmsize_t size = TIFFVStripSize(tif, rows);
        uint8_t *data;

        if (size <= 0)
        {
            TIFFClose(tif);
            return 0;
        }
        data = (uint8_t *)malloc((size_t)size);
        if (data == NULL)
        {
            TIFFClose(tif);
            return 0;
        }
        memset(data, SAMPLE_VALUE, (size_t)size);
        if (TIFFWriteEncodedStrip(tif, strip, data, size) != size)
        {
            free(data);
            TIFFClose(tif);
            return 0;
        }
        free(data);
        row += rows;
        ++strip;
    }

    TIFFClose(tif);
    return 1;
}

static int decode_and_check(void)
{
    TIFF *tif = TIFFOpen(TEST_FILE, "r");
    uint32_t *whole = NULL;
    uint32_t *by_strip = NULL;
    uint32_t *strip_raster = NULL;
    uint32_t rows_per_strip = 0;
    uint32_t expected;
    uint32_t row;
    size_t i;
    int ok = 0;
    int pixels_ok = 1;

    if (tif == NULL)
    {
        goto cleanup;
    }

    TIFFGetFieldDefaulted(tif, TIFFTAG_ROWSPERSTRIP, &rows_per_strip);
    if (rows_per_strip != ROWS_PER_STRIP)
    {
        fprintf(stderr,
                "compression %u, subsampling %ux%u: unexpected "
                "RowsPerStrip: %u\n",
                current_compression, H_SUBSAMPLING, V_SUBSAMPLING,
                rows_per_strip);
        goto cleanup;
    }

    whole = (uint32_t *)calloc((size_t)WIDTH * HEIGHT, sizeof(uint32_t));
    by_strip = (uint32_t *)calloc((size_t)WIDTH * HEIGHT, sizeof(uint32_t));
    strip_raster =
        (uint32_t *)calloc((size_t)WIDTH * rows_per_strip, sizeof(uint32_t));
    if (whole == NULL || by_strip == NULL || strip_raster == NULL)
    {
        goto cleanup;
    }

    if (!TIFFReadRGBAImageOriented(tif, WIDTH, HEIGHT, whole,
                                   ORIENTATION_TOPLEFT, 1))
    {
        goto cleanup;
    }

    expected = EXPECTED_PIXEL;
    for (i = 0; i < (size_t)WIDTH * HEIGHT; ++i)
    {
        if (whole[i] != expected)
        {
            fprintf(stderr,
                    "compression %u, subsampling %ux%u: whole-image decode "
                    "is non-uniform at pixel %zu: "
                    "0x%08x != 0x%08x\n",
                    current_compression, H_SUBSAMPLING, V_SUBSAMPLING, i,
                    whole[i], expected);
            pixels_ok = 0;
            break;
        }
    }

    for (row = 0; row < HEIGHT; row += rows_per_strip)
    {
        const uint32_t rows =
            row + rows_per_strip > HEIGHT ? HEIGHT - row : rows_per_strip;
        uint32_t y;

        memset(strip_raster, 0,
               (size_t)WIDTH * rows_per_strip * sizeof(uint32_t));
        if (!TIFFReadRGBAStripExt(tif, row, strip_raster, 1))
        {
            goto cleanup;
        }
        for (y = 0; y < rows; ++y)
        {
            memcpy(by_strip + (size_t)(row + rows - 1U - y) * WIDTH,
                   strip_raster + (size_t)y * WIDTH,
                   (size_t)WIDTH * sizeof(uint32_t));
        }
    }

    for (i = 0; i < (size_t)WIDTH * HEIGHT; ++i)
    {
        if (by_strip[i] != whole[i])
        {
            fprintf(stderr,
                    "compression %u, subsampling %ux%u: whole/strip "
                    "mismatch at pixel %zu: strip=0x%08x whole=0x%08x\n",
                    current_compression, H_SUBSAMPLING, V_SUBSAMPLING, i,
                    by_strip[i], whole[i]);
            pixels_ok = 0;
            break;
        }
    }
    for (i = 0; i < (size_t)WIDTH * HEIGHT; ++i)
    {
        if (by_strip[i] != expected)
        {
            fprintf(stderr,
                    "compression %u, subsampling %ux%u: strip decode is "
                    "non-uniform at pixel %zu: 0x%08x != 0x%08x\n",
                    current_compression, H_SUBSAMPLING, V_SUBSAMPLING, i,
                    by_strip[i], expected);
            pixels_ok = 0;
            break;
        }
    }

    ok = pixels_ok;

cleanup:
    free(strip_raster);
    free(by_strip);
    free(whole);
    if (tif != NULL)
    {
        TIFFClose(tif);
    }
    return ok;
}

int main(void)
{
    static const uint16_t compressions[] = {COMPRESSION_NONE, COMPRESSION_LZW};
    size_t i;
    int result = 0;

    for (i = 0; i < sizeof(compressions) / sizeof(compressions[0]); ++i)
    {
        current_compression = compressions[i];
        if (current_compression != COMPRESSION_NONE &&
            !TIFFIsCODECConfigured(current_compression))
        {
            fprintf(stderr,
                    "compression %u not configured, skipping that case\n",
                    current_compression);
            continue;
        }
        if (!write_test_file(current_compression))
        {
            fprintf(stderr,
                    "compression %u, subsampling %ux%u: failed to write "
                    "test TIFF\n",
                    current_compression, H_SUBSAMPLING, V_SUBSAMPLING);
            result = 1;
        }
        else if (!decode_and_check())
        {
            result = 1;
        }
        if (getenv("LIBTIFF_KEEP_TEST_FILE") == NULL)
        {
            remove(TEST_FILE);
        }
    }

    return result;
}
