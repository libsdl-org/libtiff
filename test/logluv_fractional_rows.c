/*
 * Copyright (c) 2026, libtiff contributors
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
 * EXPRESS OR IMPLIED, INCLUDING BUT NOT LIMITED TO ANY WARRANTIES OF
 * MERCHANTABILITY, FITNESS FOR A PARTICULAR PURPOSE OR NON-INFRINGEMENT.
 * IN NO EVENT SHALL SAM LEFFLER OR SILICON GRAPHICS BE LIABLE FOR ANY
 * DAMAGES WHATSOEVER RESULTING FROM THE USE OF THIS SOFTWARE.
 */

/*
 * TIFF Library
 *
 * Regression test for the LogLuv strip/tile row-multiple precondition.
 *
 * LogLuvDecodeStrip/Tile and LogLuvEncodeStrip/Tile walk a caller buffer in
 * whole rows:
 *
 *     while (cc && decoderow(tif, bp, rowlen, s)) { bp += rowlen; cc -= rowlen; }
 *
 * cc is a signed tmsize_t.  If a caller passes a byte count that is not a
 * whole number of rows, cc -= rowlen drives cc negative and the loop never
 * terminates, writing past the end of the caller's buffer (CWE-787).
 *
 * Historically that precondition was guarded only by
 *
 *     assert(cc % rowlen == 0);
 *
 * which is compiled out whenever NDEBUG is defined -- i.e. in every release
 * build.  The codec now rejects the case at runtime instead.
 *
 * This test asserts that TIFFReadEncodedTile()/TIFFReadEncodedStrip() on a
 * SGILOG/LogLuv image with a fractional-row size return failure rather than
 * reading past the buffer.  On a build without the runtime guard the test
 * will fault or hang rather than fail cleanly, which is itself the signal.
 */

#include "tif_config.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#ifdef HAVE_UNISTD_H
#include <unistd.h>
#endif

#include "tiffio.h"

#define WIDTH 32
#define HEIGHT 32

/* Write a tiled SGILOG/LogLuv image large enough to have a well-defined
 * tile row size, and return its row length via *rowlen_out. */
static int make_logluv_tiled(const char *path, tmsize_t *rowlen_out)
{
    TIFF *tif = TIFFOpen(path, "w");
    uint32_t tile_w = WIDTH;
    uint32_t tile_h = HEIGHT;

    if (tif == NULL)
        return -1;

    TIFFSetField(tif, TIFFTAG_IMAGEWIDTH, WIDTH);
    TIFFSetField(tif, TIFFTAG_IMAGELENGTH, HEIGHT);
    TIFFSetField(tif, TIFFTAG_BITSPERSAMPLE, 16);
    TIFFSetField(tif, TIFFTAG_SAMPLESPERPIXEL, 3);
    TIFFSetField(tif, TIFFTAG_PHOTOMETRIC, PHOTOMETRIC_LOGLUV);
    TIFFSetField(tif, TIFFTAG_PLANARCONFIG, PLANARCONFIG_CONTIG);
    TIFFSetField(tif, TIFFTAG_COMPRESSION, COMPRESSION_SGILOG);
    TIFFSetField(tif, TIFFTAG_TILEWIDTH, tile_w);
    TIFFSetField(tif, TIFFTAG_TILELENGTH, tile_h);

    {
        tmsize_t ts = TIFFTileSize(tif);
        void *b = calloc(1, ts > 0 ? (size_t)ts : 1);
        if (b == NULL)
        {
            TIFFClose(tif);
            return -1;
        }
        if (TIFFWriteTile(tif, b, 0, 0, 0, 0) == (tmsize_t)(-1))
        {
            free(b);
            TIFFClose(tif);
            return -1;
        }
        free(b);
    }

    *rowlen_out = TIFFTileRowSize(tif);
    TIFFClose(tif);
    return 0;
}

static int make_logluv_stripped(const char *path, tmsize_t *rowlen_out)
{
    TIFF *tif = TIFFOpen(path, "w");

    if (tif == NULL)
        return -1;

    TIFFSetField(tif, TIFFTAG_IMAGEWIDTH, WIDTH);
    TIFFSetField(tif, TIFFTAG_IMAGELENGTH, HEIGHT);
    TIFFSetField(tif, TIFFTAG_BITSPERSAMPLE, 16);
    TIFFSetField(tif, TIFFTAG_SAMPLESPERPIXEL, 3);
    TIFFSetField(tif, TIFFTAG_PHOTOMETRIC, PHOTOMETRIC_LOGLUV);
    TIFFSetField(tif, TIFFTAG_PLANARCONFIG, PLANARCONFIG_CONTIG);
    TIFFSetField(tif, TIFFTAG_COMPRESSION, COMPRESSION_SGILOG);
    TIFFSetField(tif, TIFFTAG_ROWSPERSTRIP, HEIGHT);

    {
        tmsize_t ss = TIFFStripSize(tif);
        void *b = calloc(1, ss > 0 ? (size_t)ss : 1);
        if (b == NULL)
        {
            TIFFClose(tif);
            return -1;
        }
        if (TIFFWriteEncodedStrip(tif, 0, b, ss) == (tmsize_t)(-1))
        {
            free(b);
            TIFFClose(tif);
            return -1;
        }
        free(b);
    }

    *rowlen_out = TIFFScanlineSize(tif);
    TIFFClose(tif);
    return 0;
}

/* A size that is deliberately not a whole number of rows. */
static tmsize_t fractional_size(tmsize_t rowlen)
{
    if (rowlen < 2)
        return 0;
    return rowlen + rowlen / 2;
}

static int test_tile(const char *path)
{
    TIFF *tif;
    tmsize_t rowlen = 0, sz, rc;
    void *buf;

    if (make_logluv_tiled(path, &rowlen) != 0)
    {
        fprintf(stderr, "Could not write %s\n", path);
        return 1;
    }
    if (rowlen == 0)
    {
        fprintf(stderr, "Tile row size is zero, cannot test\n");
        return 1;
    }

    tif = TIFFOpen(path, "r");
    if (tif == NULL)
    {
        fprintf(stderr, "Could not reopen %s\n", path);
        return 1;
    }

    sz = fractional_size(rowlen);
    buf = malloc((size_t)sz);
    if (buf == NULL)
    {
        TIFFClose(tif);
        return 1;
    }
    memset(buf, 0x41, (size_t)sz);

    fprintf(stderr, "LogLuv tile: rowlen=%ld fractional size=%ld (size %% rowlen = %ld)\n",
            (long)rowlen, (long)sz, (long)(sz % rowlen));

    rc = TIFFReadEncodedTile(tif, 0, buf, sz);
    if (rc != (tmsize_t)(-1) && rc != 0)
    {
        fprintf(stderr,
                "TIFFReadEncodedTile() accepted a fractional row count "
                "(%ld); expected failure\n",
                (long)rc);
        free(buf);
        TIFFClose(tif);
        return 1;
    }

    fprintf(stderr, "Tile: fractional row count correctly rejected (%ld)\n", (long)rc);
    free(buf);
    TIFFClose(tif);
    return 0;
}

static int test_strip(const char *path)
{
    TIFF *tif;
    tmsize_t rowlen = 0, sz, rc;
    void *buf;

    if (make_logluv_stripped(path, &rowlen) != 0)
    {
        fprintf(stderr, "Could not write %s\n", path);
        return 1;
    }
    if (rowlen == 0)
    {
        fprintf(stderr, "Scanline size is zero, cannot test\n");
        return 1;
    }

    tif = TIFFOpen(path, "r");
    if (tif == NULL)
    {
        fprintf(stderr, "Could not reopen %s\n", path);
        return 1;
    }

    sz = fractional_size(rowlen);
    buf = malloc((size_t)sz);
    if (buf == NULL)
    {
        TIFFClose(tif);
        return 1;
    }
    memset(buf, 0x41, (size_t)sz);

    fprintf(stderr, "LogLuv strip: rowlen=%ld fractional size=%ld (size %% rowlen = %ld)\n",
            (long)rowlen, (long)sz, (long)(sz % rowlen));

    rc = TIFFReadEncodedStrip(tif, 0, buf, sz);
    if (rc != (tmsize_t)(-1) && rc != 0)
    {
        fprintf(stderr,
                "TIFFReadEncodedStrip() accepted a fractional row count "
                "(%ld); expected failure\n",
                (long)rc);
        free(buf);
        TIFFClose(tif);
        return 1;
    }

    fprintf(stderr, "Strip: fractional row count correctly rejected (%ld)\n", (long)rc);
    free(buf);
    TIFFClose(tif);
    return 0;
}

int main(int argc, char **argv)
{
    int status = 0;
    (void)argc;
    (void)argv;

    status |= test_tile("logluv_frac_tile.tif");
    status |= test_strip("logluv_frac_strip.tif");

    remove("logluv_frac_tile.tif");
    remove("logluv_frac_strip.tif");

    return status;
}
