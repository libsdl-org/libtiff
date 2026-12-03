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
 *     while (cc && decoderow(tif, bp, rowlen, s)) { bp += rowlen; cc -= rowlen;
 * }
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
 * This test asserts that TIFFReadEncodedTile()/TIFFReadEncodedStrip() and
 * TIFFWriteEncodedTile()/TIFFWriteEncodedStrip() on a SGILOG/LogLuv image
 * with a fractional-row size return failure.  The read buffer is allocated
 * at the full tile/strip size and filled with a canary, and the bytes past
 * the fractional count are checked afterwards, so an overflowing decoder is
 * detected deterministically rather than only under a sanitizer or an
 * assert.  (On an unguarded build the overrun is limited to the remaining
 * rows of the strip or tile; on encode the same pattern over-reads the
 * caller's buffer, which only a sanitizer can see.)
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
    {
        return -1;
    }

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
    {
        return -1;
    }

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
    {
        return 0;
    }
    return rowlen + rowlen / 2;
}

#define CANARY 0x41

/* Check that buf[from, to) still holds the canary value. */
static int canary_intact(const unsigned char *buf, tmsize_t from, tmsize_t to,
                         const char *what)
{
    tmsize_t i;
    for (i = from; i < to; i++)
    {
        if (buf[i] != CANARY)
        {
            fprintf(stderr,
                    "%s wrote %ld bytes past the fractional count "
                    "(offset %ld changed)\n",
                    what, (long)(i - from + 1), (long)i);
            return 0;
        }
    }
    return 1;
}

static int test_tile(const char *path)
{
    TIFF *tif;
    tmsize_t rowlen = 0, full, sz, rc;
    unsigned char *buf;
    int status = 0;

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

    /* Allocate the full tile size but pass a fractional count, so that an
     * overflowing decoder changes canary bytes we can check instead of
     * writing past the allocation. */
    full = TIFFTileSize(tif);
    sz = fractional_size(rowlen);
    if (full <= sz)
    {
        fprintf(stderr, "Tile size %ld not above fractional size %ld\n",
                (long)full, (long)sz);
        TIFFClose(tif);
        return 1;
    }
    buf = (unsigned char *)malloc((size_t)full);
    if (buf == NULL)
    {
        TIFFClose(tif);
        return 1;
    }
    memset(buf, CANARY, (size_t)full);

    fprintf(stderr,
            "LogLuv tile: rowlen=%ld fractional size=%ld (size %% rowlen = "
            "%ld)\n",
            (long)rowlen, (long)sz, (long)(sz % rowlen));

    rc = TIFFReadEncodedTile(tif, 0, buf, sz);
    if (rc != (tmsize_t)(-1))
    {
        fprintf(stderr,
                "TIFFReadEncodedTile() accepted a fractional row count "
                "(%ld); expected failure\n",
                (long)rc);
        status = 1;
    }
    if (!canary_intact(buf, sz, full, "TIFFReadEncodedTile()"))
    {
        status = 1;
    }

    if (status == 0)
    {
        fprintf(stderr, "Tile: fractional row count correctly rejected\n");
    }
    free(buf);
    TIFFClose(tif);
    return status;
}

static int test_strip(const char *path)
{
    TIFF *tif;
    tmsize_t rowlen = 0, full, sz, rc;
    unsigned char *buf;
    int status = 0;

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

    full = TIFFStripSize(tif);
    sz = fractional_size(rowlen);
    if (full <= sz)
    {
        fprintf(stderr, "Strip size %ld not above fractional size %ld\n",
                (long)full, (long)sz);
        TIFFClose(tif);
        return 1;
    }
    buf = (unsigned char *)malloc((size_t)full);
    if (buf == NULL)
    {
        TIFFClose(tif);
        return 1;
    }
    memset(buf, CANARY, (size_t)full);

    fprintf(stderr,
            "LogLuv strip: rowlen=%ld fractional size=%ld (size %% rowlen = "
            "%ld)\n",
            (long)rowlen, (long)sz, (long)(sz % rowlen));

    rc = TIFFReadEncodedStrip(tif, 0, buf, sz);
    if (rc != (tmsize_t)(-1))
    {
        fprintf(stderr,
                "TIFFReadEncodedStrip() accepted a fractional row count "
                "(%ld); expected failure\n",
                (long)rc);
        status = 1;
    }
    if (!canary_intact(buf, sz, full, "TIFFReadEncodedStrip()"))
    {
        status = 1;
    }

    if (status == 0)
    {
        fprintf(stderr, "Strip: fractional row count correctly rejected\n");
    }
    free(buf);
    TIFFClose(tif);
    return status;
}

/* Encode-side rejection: a fractional byte count passed to the encoders
 * must fail cleanly as well (an unguarded encoder over-reads the caller's
 * buffer, which only a sanitizer would detect). The valid full-size write
 * afterwards must still succeed. */
static int test_encode(const char *path, int tiled)
{
    TIFF *tif = TIFFOpen(path, "w");
    tmsize_t rowlen, full, sz, rc;
    unsigned char *buf;
    int status = 0;

    if (tif == NULL)
    {
        fprintf(stderr, "Could not create %s\n", path);
        return 1;
    }
    TIFFSetField(tif, TIFFTAG_IMAGEWIDTH, WIDTH);
    TIFFSetField(tif, TIFFTAG_IMAGELENGTH, HEIGHT);
    TIFFSetField(tif, TIFFTAG_BITSPERSAMPLE, 16);
    TIFFSetField(tif, TIFFTAG_SAMPLESPERPIXEL, 3);
    TIFFSetField(tif, TIFFTAG_PHOTOMETRIC, PHOTOMETRIC_LOGLUV);
    TIFFSetField(tif, TIFFTAG_PLANARCONFIG, PLANARCONFIG_CONTIG);
    TIFFSetField(tif, TIFFTAG_COMPRESSION, COMPRESSION_SGILOG);
    if (tiled)
    {
        TIFFSetField(tif, TIFFTAG_TILEWIDTH, WIDTH);
        TIFFSetField(tif, TIFFTAG_TILELENGTH, HEIGHT);
        rowlen = TIFFTileRowSize(tif);
        full = TIFFTileSize(tif);
    }
    else
    {
        TIFFSetField(tif, TIFFTAG_ROWSPERSTRIP, HEIGHT);
        rowlen = TIFFScanlineSize(tif);
        full = TIFFStripSize(tif);
    }
    sz = fractional_size(rowlen);
    if (rowlen == 0 || full <= sz)
    {
        fprintf(stderr, "%s: unusable geometry\n", path);
        TIFFClose(tif);
        return 1;
    }
    buf = (unsigned char *)calloc(1, (size_t)full);
    if (buf == NULL)
    {
        TIFFClose(tif);
        return 1;
    }

    rc = tiled ? TIFFWriteEncodedTile(tif, 0, buf, sz)
               : TIFFWriteEncodedStrip(tif, 0, buf, sz);
    if (rc != (tmsize_t)(-1))
    {
        fprintf(stderr,
                "%s with a fractional row count returned %ld; expected "
                "failure\n",
                tiled ? "TIFFWriteEncodedTile()" : "TIFFWriteEncodedStrip()",
                (long)rc);
        status = 1;
    }

    rc = tiled ? TIFFWriteEncodedTile(tif, 0, buf, full)
               : TIFFWriteEncodedStrip(tif, 0, buf, full);
    if (rc != full)
    {
        fprintf(stderr, "%s: valid full-size write failed (%ld)\n", path,
                (long)rc);
        status = 1;
    }

    if (status == 0)
    {
        fprintf(stderr,
                "%s encode: fractional row count correctly "
                "rejected\n",
                tiled ? "Tile" : "Strip");
    }
    free(buf);
    TIFFClose(tif);
    return status;
}

int main(int argc, char **argv)
{
    int status = 0;
    (void)argc;
    (void)argv;

    /* Built without SGILog: skip with status 77 (Autotools skip; CMake
     * SKIP_REGULAR_EXPRESSION). */
    if (!TIFFIsCODECConfigured(COMPRESSION_SGILOG))
    {
        fprintf(stderr,
                "SGILog compression support is not configured: skipped\n");
        return 77;
    }

    status |= test_tile("logluv_frac_tile.tif");
    status |= test_strip("logluv_frac_strip.tif");
    status |= test_encode("logluv_frac_enc_tile.tif", 1);
    status |= test_encode("logluv_frac_enc_strip.tif", 0);

    remove("logluv_frac_tile.tif");
    remove("logluv_frac_strip.tif");
    remove("logluv_frac_enc_tile.tif");
    remove("logluv_frac_enc_strip.tif");

    return status;
}
