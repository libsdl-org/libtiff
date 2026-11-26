/*
 * Copyright (c) 2026, Minseok Kim <kor8821@gmail.com>
 *
 * Permission to use, copy, modify, distribute, and sell this software and
 * its documentation for any purpose is hereby granted without fee, provided
 * that (i) the above copyright notices and this permission notice appear in
 * all copies of the software and related documentation, and (ii) the names of
 * the authors may not be used in any advertising or
 * publicity relating to the software without the specific, prior written
 * permission of the authors.
 *
 * THE SOFTWARE IS PROVIDED "AS-IS" AND WITHOUT WARRANTY OF ANY KIND,
 * EXPRESS, IMPLIED OR OTHERWISE, INCLUDING WITHOUT LIMITATION, ANY
 * WARRANTY OF MERCHANTABILITY OR FITNESS FOR A PARTICULAR PURPOSE.
 *
 * IN NO EVENT SHALL THE AUTHORS BE LIABLE FOR
 * ANY SPECIAL, INCIDENTAL, INDIRECT OR CONSEQUENTIAL DAMAGES OF ANY KIND,
 * OR ANY DAMAGES WHATSOEVER RESULTING FROM LOSS OF USE, DATA OR PROFITS,
 * WHETHER OR NOT ADVISED OF THE POSSIBILITY OF DAMAGE, AND ON ANY THEORY OF
 * LIABILITY, ARISING OUT OF OR IN CONNECTION WITH THE USE OR PERFORMANCE
 * OF THIS SOFTWARE.
 */

/* ===========  Purpose ===============================================
 * TIFFTAG_COLORMAP and TIFFTAG_TRANSFERFUNCTION are allocated with
 * 2**BitsPerSample entries at the time the tag is set, and the length
 * they were allocated for is stored with them.  This test checks that
 * the stored length cannot go stale:
 *
 *  - a ColorMap set while BitsPerSample was smaller is cancelled when
 *    BitsPerSample grows, rather than left as an array that is shorter
 *    than the tag it describes,
 *  - the same for the TransferFunction,
 *  - TIFFSetField() rejects a ColorMap with a missing plane instead of
 *    reporting success and leaving a NULL pointer behind,
 *  - a ColorMap that is still long enough for a narrower BitsPerSample
 *    survives the change, since discarding it would write a Palette image
 *    with no ColorMap,
 *  - TIFFSetField() rejects a TransferFunction with a missing curve and
 *    keeps the curves that were already installed,
 *  - a ColorMap set for the BitsPerSample that is finally used still
 *    round-trips through a file unchanged.
 */

#include "tif_config.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#ifdef HAVE_UNISTD_H
#include <unistd.h> /* for unlink() on linux */
#endif

#include "tiffio.h"

#define SMALL_BPS 1
#define SMALL_COUNT (1 << SMALL_BPS)
#define FINAL_BPS 8
#define FINAL_COUNT (1 << FINAL_BPS)
#define NARROW_BPS 4
#define NARROW_COUNT (1 << NARROW_BPS)

static const char *filename = "test_colormap_bitspersample.tif";

static const uint16_t width = 4;
static const uint16_t length = 4;
static const uint16_t rows_per_strip = 4;

static uint16_t small_map[SMALL_COUNT];
static uint16_t final_map[3][FINAL_COUNT];
static uint16_t curve[FINAL_COUNT];

/* Write the tags that any of the images below needs. */
static int write_basic_tags(TIFF *tif, uint16_t bps, uint16_t photometric)
{
    if (!TIFFSetField(tif, TIFFTAG_IMAGEWIDTH, width) ||
        !TIFFSetField(tif, TIFFTAG_IMAGELENGTH, length) ||
        !TIFFSetField(tif, TIFFTAG_SAMPLESPERPIXEL, 1) ||
        !TIFFSetField(tif, TIFFTAG_BITSPERSAMPLE, bps) ||
        !TIFFSetField(tif, TIFFTAG_PHOTOMETRIC, photometric) ||
        !TIFFSetField(tif, TIFFTAG_PLANARCONFIG, PLANARCONFIG_CONTIG) ||
        !TIFFSetField(tif, TIFFTAG_ROWSPERSTRIP, rows_per_strip))
    {
        fprintf(stderr, "Can't set basic tags.\n");
        return 1;
    }
    return 0;
}

/* A ColorMap allocated for BitsPerSample=1 must not survive into a
 * directory that says BitsPerSample=8: it is two entries long, and every
 * reader of the tag would take it to be 256. */
static int test_colormap_is_cancelled(void)
{
    TIFF *tif;
    TIFFErrorHandler warnHandler;
    const uint16_t *r;
    const uint16_t *g;
    const uint16_t *b;
    int ret;

    tif = TIFFOpen(filename, "w");
    if (tif == NULL)
    {
        fprintf(stderr, "Can't create %s.\n", filename);
        return 1;
    }
    if (write_basic_tags(tif, SMALL_BPS, PHOTOMETRIC_PALETTE))
        goto failure;
    if (!TIFFSetField(tif, TIFFTAG_COLORMAP, small_map, small_map, small_map))
    {
        fprintf(stderr, "Can't set a ColorMap for BitsPerSample=%d.\n",
                SMALL_BPS);
        goto failure;
    }
    /* Suppress the expected warning about the ColorMap being cancelled. */
    warnHandler = TIFFSetWarningHandler(NULL);
    ret = TIFFSetField(tif, TIFFTAG_BITSPERSAMPLE, FINAL_BPS);
    TIFFSetWarningHandler(warnHandler);
    if (!ret)
    {
        fprintf(stderr, "Can't change BitsPerSample to %d.\n", FINAL_BPS);
        goto failure;
    }
    if (TIFFGetField(tif, TIFFTAG_COLORMAP, &r, &g, &b))
    {
        fprintf(stderr,
                "ColorMap of %d entries survived a BitsPerSample change to "
                "%d.\n",
                SMALL_COUNT, FINAL_BPS);
        goto failure;
    }
    TIFFClose(tif);
    unlink(filename);
    return 0;

failure:
    TIFFClose(tif);
    unlink(filename);
    return 1;
}

/* Same for the TransferFunction. */
static int test_transferfunction_is_cancelled(void)
{
    TIFF *tif;
    TIFFErrorHandler warnHandler;
    /* TIFFGetField() consumes three pointers for TIFFTAG_TRANSFERFUNCTION
     * whatever SamplesPerPixel is, so three have to be supplied. */
    const uint16_t *tf0;
    const uint16_t *tf1;
    const uint16_t *tf2;
    int ret;

    tif = TIFFOpen(filename, "w");
    if (tif == NULL)
    {
        fprintf(stderr, "Can't create %s.\n", filename);
        return 1;
    }
    if (write_basic_tags(tif, SMALL_BPS, PHOTOMETRIC_MINISBLACK))
        goto failure;
    if (!TIFFSetField(tif, TIFFTAG_TRANSFERFUNCTION, curve))
    {
        fprintf(stderr, "Can't set a TransferFunction for BitsPerSample=%d.\n",
                SMALL_BPS);
        goto failure;
    }
    /* Suppress the expected warning about the curve being cancelled. */
    warnHandler = TIFFSetWarningHandler(NULL);
    ret = TIFFSetField(tif, TIFFTAG_BITSPERSAMPLE, FINAL_BPS);
    TIFFSetWarningHandler(warnHandler);
    if (!ret)
    {
        fprintf(stderr, "Can't change BitsPerSample to %d.\n", FINAL_BPS);
        goto failure;
    }
    if (TIFFGetField(tif, TIFFTAG_TRANSFERFUNCTION, &tf0, &tf1, &tf2))
    {
        fprintf(stderr,
                "TransferFunction of %d entries survived a BitsPerSample "
                "change to %d.\n",
                SMALL_COUNT, FINAL_BPS);
        goto failure;
    }
    TIFFClose(tif);
    unlink(filename);
    return 0;

failure:
    TIFFClose(tif);
    unlink(filename);
    return 1;
}

/* A ColorMap is three planes.  A missing one has to be refused when the
 * tag is set, not dereferenced when the directory is written. */
static int test_incomplete_colormap_is_refused(void)
{
    TIFF *tif;
    TIFFErrorHandler errHandler;
    int ret;

    tif = TIFFOpen(filename, "w");
    if (tif == NULL)
    {
        fprintf(stderr, "Can't create %s.\n", filename);
        return 1;
    }
    if (write_basic_tags(tif, FINAL_BPS, PHOTOMETRIC_PALETTE))
        goto failure;
    /* Suppress the expected error message about the missing plane. */
    errHandler = TIFFSetErrorHandler(NULL);
    ret = TIFFSetField(tif, TIFFTAG_COLORMAP, final_map[0], final_map[1],
                       (uint16_t *)NULL);
    TIFFSetErrorHandler(errHandler);
    if (ret)
    {
        fprintf(stderr, "ColorMap with a missing plane was accepted.\n");
        /* Keep TIFFClose() from writing the directory, which is where the
         * missing plane would be dereferenced. */
        TIFFUnsetField(tif, TIFFTAG_COLORMAP);
        goto failure;
    }
    TIFFClose(tif);
    unlink(filename);
    return 0;

failure:
    TIFFClose(tif);
    unlink(filename);
    return 1;
}

/* A ColorMap allocated for BitsPerSample=8 is 256 entries long, which is
 * more than a directory that says BitsPerSample=4 needs.  Cancelling it
 * there would write a Palette image whose required ColorMap is missing, so
 * the planes stay and only the recorded length follows. */
static int test_colormap_survives_narrowing(void)
{
    TIFF *tif;
    TIFFErrorHandler warnHandler;
    const uint16_t *r;
    const uint16_t *g;
    const uint16_t *b;
    int ret;

    tif = TIFFOpen(filename, "w");
    if (tif == NULL)
    {
        fprintf(stderr, "Can't create %s.\n", filename);
        return 1;
    }
    if (write_basic_tags(tif, FINAL_BPS, PHOTOMETRIC_PALETTE))
        goto failure;
    if (!TIFFSetField(tif, TIFFTAG_COLORMAP, final_map[0], final_map[1],
                      final_map[2]))
    {
        fprintf(stderr, "Can't set a ColorMap for BitsPerSample=%d.\n",
                FINAL_BPS);
        goto failure;
    }
    /* No warning is expected here, but suppress one rather than let it
     * decide the result. */
    warnHandler = TIFFSetWarningHandler(NULL);
    ret = TIFFSetField(tif, TIFFTAG_BITSPERSAMPLE, NARROW_BPS);
    TIFFSetWarningHandler(warnHandler);
    if (!ret)
    {
        fprintf(stderr, "Can't change BitsPerSample to %d.\n", NARROW_BPS);
        goto failure;
    }
    if (!TIFFGetField(tif, TIFFTAG_COLORMAP, &r, &g, &b))
    {
        fprintf(stderr,
                "ColorMap of %d entries did not survive a BitsPerSample "
                "change to %d, which needs only %d.\n",
                FINAL_COUNT, NARROW_BPS, NARROW_COUNT);
        goto failure;
    }
    if (r[1] != final_map[0][1] || g[1] != final_map[1][1] ||
        b[1] != final_map[2][1])
    {
        fprintf(stderr, "ColorMap contents changed with BitsPerSample.\n");
        goto failure;
    }
    TIFFClose(tif);
    unlink(filename);
    return 0;

failure:
    TIFFClose(tif);
    unlink(filename);
    return 1;
}

/* As for the ColorMap, a TransferFunction with a missing curve has to be
 * refused before anything is installed, so that the curves the caller set
 * earlier are still there afterwards. */
static int test_incomplete_transferfunction_is_refused(void)
{
    TIFF *tif;
    TIFFErrorHandler errHandler;
    const uint16_t *r;
    const uint16_t *g;
    const uint16_t *b;
    int ret;

    tif = TIFFOpen(filename, "w");
    if (tif == NULL)
    {
        fprintf(stderr, "Can't create %s.\n", filename);
        return 1;
    }
    if (write_basic_tags(tif, FINAL_BPS, PHOTOMETRIC_RGB))
        goto failure;
    if (!TIFFSetField(tif, TIFFTAG_SAMPLESPERPIXEL, 3))
    {
        fprintf(stderr, "Can't set SamplesPerPixel.\n");
        goto failure;
    }
    if (!TIFFSetField(tif, TIFFTAG_TRANSFERFUNCTION, curve, curve, curve))
    {
        fprintf(stderr, "Can't set three TransferFunction curves.\n");
        goto failure;
    }
    /* Suppress the expected error message about the missing curve. */
    errHandler = TIFFSetErrorHandler(NULL);
    ret = TIFFSetField(tif, TIFFTAG_TRANSFERFUNCTION, curve, curve,
                       (uint16_t *)NULL);
    TIFFSetErrorHandler(errHandler);
    if (ret)
    {
        fprintf(stderr,
                "TransferFunction with a missing curve was accepted.\n");
        TIFFUnsetField(tif, TIFFTAG_TRANSFERFUNCTION);
        goto failure;
    }
    if (!TIFFGetField(tif, TIFFTAG_TRANSFERFUNCTION, &r, &g, &b) ||
        r == NULL || g == NULL || b == NULL)
    {
        fprintf(stderr,
                "A refused TransferFunction cancelled the curves that were "
                "already set.\n");
        goto failure;
    }
    TIFFClose(tif);
    unlink(filename);
    return 0;

failure:
    TIFFClose(tif);
    unlink(filename);
    return 1;
}

/* The ordinary case still has to work end to end. */
static int test_colormap_roundtrip(void)
{
    TIFF *tif;
    const uint16_t *cm[3];
    unsigned char buf[4];
    uint32_t row;
    int i;
    int l;

    tif = TIFFOpen(filename, "w");
    if (tif == NULL)
    {
        fprintf(stderr, "Can't create %s.\n", filename);
        return 1;
    }
    if (write_basic_tags(tif, FINAL_BPS, PHOTOMETRIC_PALETTE))
        goto failure;
    if (!TIFFSetField(tif, TIFFTAG_COLORMAP, final_map[0], final_map[1],
                      final_map[2]))
    {
        fprintf(stderr, "Can't set a ColorMap for BitsPerSample=%d.\n",
                FINAL_BPS);
        goto failure;
    }
    memset(buf, 0, sizeof(buf));
    for (row = 0; row < length; row++)
    {
        if (TIFFWriteScanline(tif, buf, row, 0) < 0)
        {
            fprintf(stderr, "Can't write scanline %u.\n", row);
            goto failure;
        }
    }
    TIFFClose(tif);

    tif = TIFFOpen(filename, "r");
    if (tif == NULL)
    {
        fprintf(stderr, "Can't open %s for reading.\n", filename);
        return 1;
    }
    if (!TIFFGetField(tif, TIFFTAG_COLORMAP, &cm[0], &cm[1], &cm[2]))
    {
        fprintf(stderr, "ColorMap not found in %s.\n", filename);
        goto failure;
    }
    for (i = 0; i < 3; i++)
    {
        for (l = 0; l < FINAL_COUNT; l++)
        {
            if (cm[i][l] != final_map[i][l])
            {
                fprintf(stderr,
                        "ColorMap plane %d entry %d is %u, expected %u.\n", i,
                        l, cm[i][l], final_map[i][l]);
                goto failure;
            }
        }
    }
    TIFFClose(tif);
    unlink(filename);
    return 0;

failure:
    TIFFClose(tif);
    unlink(filename);
    return 1;
}

int main(void)
{
    int i;
    int l;
    int failed = 0;

    for (l = 0; l < SMALL_COUNT; l++)
    {
        small_map[l] = (uint16_t)(l * 0xffff / (SMALL_COUNT - 1));
    }
    for (i = 0; i < 3; i++)
    {
        for (l = 0; l < FINAL_COUNT; l++)
        {
            final_map[i][l] = (uint16_t)((l + i) * 257);
        }
    }
    for (l = 0; l < FINAL_COUNT; l++)
    {
        curve[l] = (uint16_t)(l * 257);
    }

    /* Every case is run even after one has failed, so that a report names
     * all of them rather than only the first. */
    failed |= test_colormap_is_cancelled();
    failed |= test_transferfunction_is_cancelled();
    failed |= test_incomplete_colormap_is_refused();
    failed |= test_colormap_survives_narrowing();
    failed |= test_incomplete_transferfunction_is_refused();
    failed |= test_colormap_roundtrip();

    if (failed)
        return 1;

    fprintf(stderr, "-------- Test finished OK ----------\n");
    return 0;
}
