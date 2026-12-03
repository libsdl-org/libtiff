/*
 * Copyright (c) 2026, 0b53rv3r <tripathyomm09@gmail.com>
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
 * Changing TIFFTAG_SGILOGDATAFMT after the SGILog codec has been set up must
 * take effect on the next read: the decoder must not keep writing pixels of
 * the previous size into a buffer sized for the new format.
 */

#include "tif_config.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "tiffio.h"

#define WIDTH 64
#define HEIGHT 4
#define GUARD 256

static int make_tiff(const char *filename, uint16_t photometric,
                     uint16_t compression, uint16_t spp)
{
    TIFF *tif = TIFFOpen(filename, "w");
    int16_t row[WIDTH * 3];
    uint32_t y;
    int i;

    if (tif == NULL)
    {
        return 0;
    }
    TIFFSetField(tif, TIFFTAG_IMAGEWIDTH, WIDTH);
    TIFFSetField(tif, TIFFTAG_IMAGELENGTH, HEIGHT);
    TIFFSetField(tif, TIFFTAG_COMPRESSION, compression);
    TIFFSetField(tif, TIFFTAG_PHOTOMETRIC, photometric);
    TIFFSetField(tif, TIFFTAG_PLANARCONFIG, PLANARCONFIG_CONTIG);
    TIFFSetField(tif, TIFFTAG_SAMPLESPERPIXEL, spp);
    TIFFSetField(tif, TIFFTAG_ROWSPERSTRIP, HEIGHT);
    TIFFSetField(tif, TIFFTAG_SGILOGDATAFMT, SGILOGDATAFMT_16BIT);
    for (i = 0; i < WIDTH * spp; i++)
    {
        row[i] = (int16_t)(1000 + 37 * i);
    }
    for (y = 0; y < HEIGHT; y++)
    {
        if (TIFFWriteScanline(tif, row, y, 0) < 0)
        {
            TIFFClose(tif);
            return 0;
        }
    }
    TIFFClose(tif);
    return 1;
}

/* Decode one row at 8 bit, switch to new_datafmt and read rows 1 and 0. */
static int check(const char *filename, const char *mode, int new_datafmt)
{
    TIFF *tif = TIFFOpen(filename, mode);
    unsigned char *buf = NULL;
    tmsize_t size;
    uint32_t row;
    int i, ret = 1;

    if (tif == NULL)
    {
        return 1;
    }
    TIFFSetField(tif, TIFFTAG_SGILOGDATAFMT, SGILOGDATAFMT_8BIT);
    buf = (unsigned char *)malloc((size_t)TIFFScanlineSize(tif));
    if (buf == NULL || TIFFReadScanline(tif, buf, 0, 0) < 0)
    {
        goto end;
    }
    free(buf);

    TIFFSetField(tif, TIFFTAG_SGILOGDATAFMT, new_datafmt);
    size = TIFFScanlineSize(tif);
    buf = (unsigned char *)malloc((size_t)size + GUARD);
    if (buf == NULL)
    {
        goto end;
    }
    for (row = 1;; row = 0)
    {
        memset(buf + size, 0xA5, GUARD);
        if (TIFFReadScanline(tif, buf, row, 0) < 0)
        {
            fprintf(stderr, "%s: cannot read row %u\n", filename, row);
            goto end;
        }
        for (i = 0; i < GUARD; i++)
        {
            if (buf[size + i] != 0xA5)
            {
                fprintf(stderr,
                        "%s: row %u written past the %ld byte scanline\n",
                        filename, row, (long)size);
                goto end;
            }
        }
        if (new_datafmt == SGILOGDATAFMT_16BIT)
        {
            const int16_t *l16 = (const int16_t *)buf;
            for (i = 0; i < WIDTH; i++)
            {
                if (l16[i] != (int16_t)(1000 + 37 * i))
                {
                    fprintf(stderr, "%s: row %u pixel %d is %d\n", filename,
                            row, i, l16[i]);
                    goto end;
                }
            }
        }
        if (row == 0)
        {
            break;
        }
    }
    ret = 0;
end:
    free(buf);
    TIFFClose(tif);
    return ret;
}

/*
 * Switching from SGILOGDATAFMT_RAW back to SGILOGDATAFMT_8BIT must restore 3
 * samples/pixel, and TIFFReadRGBAImage() must then work.
 */
static int check_from_raw(const char *filename)
{
    TIFF *tif = TIFFOpen(filename, "r");
    uint32_t *raster = NULL;
    uint16_t spp = 0;
    int ret = 1;

    if (tif == NULL)
    {
        return 1;
    }
    TIFFSetField(tif, TIFFTAG_SGILOGDATAFMT, SGILOGDATAFMT_RAW);
    raster = (uint32_t *)malloc((size_t)TIFFScanlineSize(tif));
    if (raster == NULL || TIFFReadScanline(tif, raster, 0, 0) < 0)
    {
        goto end;
    }
    free(raster);
    raster = NULL;
    TIFFSetField(tif, TIFFTAG_SGILOGDATAFMT, SGILOGDATAFMT_8BIT);
    TIFFGetField(tif, TIFFTAG_SAMPLESPERPIXEL, &spp);
    if (spp != 3 || TIFFScanlineSize(tif) != WIDTH * 3)
    {
        fprintf(stderr, "%s: samples/pixel %u, scanline %ld after RAW\n",
                filename, spp, (long)TIFFScanlineSize(tif));
        goto end;
    }
    raster = (uint32_t *)malloc(WIDTH * HEIGHT * sizeof(uint32_t));
    if (raster == NULL || !TIFFReadRGBAImage(tif, WIDTH, HEIGHT, raster, 0))
    {
        fprintf(stderr, "%s: TIFFReadRGBAImage() failed after RAW\n", filename);
        goto end;
    }
    ret = 0;
end:
    free(raster);
    TIFFClose(tif);
    return ret;
}

int main(void)
{
    const char *logl = "test_sgilog_datafmt_change_logl.tif";
    const char *logluv = "test_sgilog_datafmt_change_logluv.tif";
    int ret = 0;

    if (!TIFFIsCODECConfigured(COMPRESSION_SGILOG))
    {
        /* Skip with status 77 (Autotools; CMake matches the message with
         * SKIP_REGULAR_EXPRESSION). */
        fprintf(stderr,
                "SGILog compression support is not configured: skipped\n");
        return 77;
    }
    if (!make_tiff(logl, PHOTOMETRIC_LOGL, COMPRESSION_SGILOG, 1) ||
        !make_tiff(logluv, PHOTOMETRIC_LOGLUV, COMPRESSION_SGILOG24, 3))
    {
        fprintf(stderr, "Cannot create test files\n");
        return 1;
    }
    ret |= check(logl, "r", SGILOGDATAFMT_16BIT);
    ret |= check(logl, "r+", SGILOGDATAFMT_16BIT);
    ret |= check(logluv, "r", SGILOGDATAFMT_RAW);
    ret |= check(logluv, "r+", SGILOGDATAFMT_RAW);
    ret |= check_from_raw(logluv);
    if (ret == 0)
    {
        remove(logl);
        remove(logluv);
    }
    return ret;
}
