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

/*
 * TIFF Library
 *
 * Test writing PixarLog compressed data:
 * - strips, with and without RowsPerStrip, and tiles can be written;
 * - writes that are not a whole number of rows (YCbCr subsampled data, or
 *   a partial row) are rejected instead of reading past the end of the
 *   caller's buffer.
 * Input buffers are allocated with the exact size passed to libtiff, so
 * that memory checkers report any read beyond them.
 */

#include "tif_config.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#ifdef HAVE_UNISTD_H
#include <unistd.h>
#endif

#include "tiffio.h"

#define LENGTH 20

static const char filename[] = "test_pixarlog_write.tif";

static uint8_t *make_buffer(tmsize_t size)
{
    tmsize_t i;
    uint8_t *buf = (uint8_t *)malloc((size_t)size);
    if (buf == NULL)
    {
        return NULL;
    }
    for (i = 0; i < size; i++)
    {
        buf[i] = (uint8_t)(i * 7);
    }
    return buf;
}

/* tilewidth == 0: stripped image, with RowsPerStrip set unless it is 0. */
static TIFF *create(uint32_t width, uint16_t spp, uint16_t photometric,
                    uint32_t tilewidth, uint32_t rowsperstrip)
{
    TIFF *tif = TIFFOpen(filename, "w");
    if (tif == NULL)
    {
        fprintf(stderr, "Cannot create %s\n", filename);
        return NULL;
    }
    if (!TIFFSetField(tif, TIFFTAG_IMAGEWIDTH, width) ||
        !TIFFSetField(tif, TIFFTAG_IMAGELENGTH, LENGTH) ||
        !TIFFSetField(tif, TIFFTAG_BITSPERSAMPLE, 8) ||
        !TIFFSetField(tif, TIFFTAG_SAMPLESPERPIXEL, spp) ||
        !TIFFSetField(tif, TIFFTAG_PLANARCONFIG, PLANARCONFIG_CONTIG) ||
        !TIFFSetField(tif, TIFFTAG_PHOTOMETRIC, photometric) ||
        !TIFFSetField(tif, TIFFTAG_COMPRESSION, COMPRESSION_PIXARLOG) ||
        !TIFFSetField(tif, TIFFTAG_PIXARLOGDATAFMT, PIXARLOGDATAFMT_8BIT) ||
        (photometric == PHOTOMETRIC_YCBCR &&
         !TIFFSetField(tif, TIFFTAG_YCBCRSUBSAMPLING, 2, 2)) ||
        (tilewidth != 0 && (!TIFFSetField(tif, TIFFTAG_TILEWIDTH, tilewidth) ||
                            !TIFFSetField(tif, TIFFTAG_TILELENGTH, 16))) ||
        (tilewidth == 0 && rowsperstrip != 0 &&
         !TIFFSetField(tif, TIFFTAG_ROWSPERSTRIP, rowsperstrip)))
    {
        fprintf(stderr, "Cannot set tags\n");
        TIFFClose(tif);
        return NULL;
    }
    return tif;
}

/* Bytes in strip or tile i: the last strip may hold fewer rows. */
static tmsize_t strile_size(TIFF *tif, uint32_t i)
{
    uint32_t rowsperstrip, rows;

    if (TIFFIsTiled(tif))
    {
        return TIFFTileSize(tif);
    }
    TIFFGetFieldDefaulted(tif, TIFFTAG_ROWSPERSTRIP, &rowsperstrip);
    if (rowsperstrip > LENGTH)
    {
        rowsperstrip = LENGTH;
    }
    rows = LENGTH - i * rowsperstrip;
    if (rows > rowsperstrip)
    {
        rows = rowsperstrip;
    }
    return TIFFVStripSize(tif, rows);
}

/* Write every strip or tile with the same content. If check is set, read
 * the file back and compare. */
static int test_write(uint32_t width, uint16_t spp, uint32_t tilewidth,
                      uint32_t rowsperstrip, int check)
{
    TIFF *tif =
        create(width, spp, spp == 3 ? PHOTOMETRIC_RGB : PHOTOMETRIC_MINISBLACK,
               tilewidth, rowsperstrip);
    tmsize_t size;
    uint32_t i, count;
    uint8_t *buf;
    uint8_t *readbuf;
    int ret = 0;

    if (tif == NULL)
    {
        return 1;
    }
    size = strile_size(tif, 0);
    count = TIFFIsTiled(tif) ? TIFFNumberOfTiles(tif) : TIFFNumberOfStrips(tif);
    buf = make_buffer(size);
    if (buf == NULL)
    {
        TIFFClose(tif);
        return 1;
    }
    for (i = 0; i < count && ret == 0; i++)
    {
        tmsize_t cc = strile_size(tif, i);
        tmsize_t written = TIFFIsTiled(tif)
                               ? TIFFWriteEncodedTile(tif, i, buf, cc)
                               : TIFFWriteEncodedStrip(tif, i, buf, cc);
        if (written != cc)
        {
            fprintf(stderr,
                    "width=%u spp=%u tilewidth=%u rowsperstrip=%u: "
                    "writing strip/tile %u failed\n",
                    width, spp, tilewidth, rowsperstrip, i);
            ret = 1;
        }
    }
    TIFFClose(tif);
    if (ret != 0 || !check)
    {
        free(buf);
        return ret;
    }

    tif = TIFFOpen(filename, "r");
    readbuf = (uint8_t *)malloc((size_t)size);
    if (tif == NULL || readbuf == NULL)
    {
        fprintf(stderr, "Cannot read back %s\n", filename);
        ret = 1;
    }
    for (i = 0; i < count && ret == 0; i++)
    {
        tmsize_t cc = strile_size(tif, i);
        tmsize_t got = TIFFIsTiled(tif)
                           ? TIFFReadEncodedTile(tif, i, readbuf, cc)
                           : TIFFReadEncodedStrip(tif, i, readbuf, cc);
        if (got != cc || memcmp(readbuf, buf, (size_t)cc) != 0)
        {
            fprintf(stderr,
                    "width=%u spp=%u tilewidth=%u rowsperstrip=%u: "
                    "strip/tile %u does not round trip\n",
                    width, spp, tilewidth, rowsperstrip, i);
            ret = 1;
        }
    }
    if (tif != NULL)
    {
        TIFFClose(tif);
    }
    free(readbuf);
    free(buf);
    return ret;
}

/* Writing data that is not a whole number of rows must fail. */
static int test_rejected(const char *what, uint32_t width, uint16_t photometric,
                         uint32_t tilewidth, int partial_row)
{
    TIFF *tif = create(width, 3, photometric, tilewidth, LENGTH);
    tmsize_t cc;
    uint8_t *buf;
    tmsize_t written;

    if (tif == NULL)
    {
        return 1;
    }
    if (partial_row < 0) /* more rows than RowsPerStrip */
    {
        cc = TIFFScanlineSize(tif) * (LENGTH + 1);
    }
    else if (partial_row)
    {
        tmsize_t rowsize =
            tilewidth != 0 ? TIFFTileRowSize(tif) : TIFFScanlineSize(tif);
        cc = rowsize + rowsize / 2;
    }
    else
    {
        cc = TIFFStripSize(tif);
    }
    buf = make_buffer(cc);
    if (buf == NULL)
    {
        TIFFClose(tif);
        return 1;
    }
    written = tilewidth != 0 ? TIFFWriteEncodedTile(tif, 0, buf, cc)
                             : TIFFWriteEncodedStrip(tif, 0, buf, cc);
    TIFFClose(tif);
    free(buf);
    if (written != -1)
    {
        fprintf(stderr, "%s: write was not rejected\n", what);
        return 1;
    }
    return 0;
}

int main(void)
{
    int ret = 0;

    ret |= test_write(40, 1, 0, 8, 1);
    ret |= test_write(40, 3, 0, 8, 1);
    ret |= test_write(40, 3, 0, 0, 1); /* RowsPerStrip not set */
    ret |= test_write(32, 3, 32, 0, 1);
    ret |= test_write(40, 3, 16, 0, 1); /* tiles narrower than the image */
    ret |= test_rejected("partial row in strip", 40, PHOTOMETRIC_RGB, 0, 1);
    ret |= test_rejected("partial row in tile", 40, PHOTOMETRIC_RGB, 16, 1);
    ret |= test_rejected("too many rows in strip", 40, PHOTOMETRIC_RGB, 0, -1);
    /* 32x10 YCbCr 2x2 blocks of 6 bytes: 1920 bytes, not a multiple of the
     * 63 * 3 = 189 samples of a PixarLog row. */
    ret |= test_rejected("YCbCr subsampled strip", 63, PHOTOMETRIC_YCBCR, 0, 0);

    unlink(filename);
    return ret;
}
