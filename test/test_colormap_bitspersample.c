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
 *    with no ColorMap, is written with the narrower length, and is
 *    restored in full when BitsPerSample is widened back again,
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
    {
        goto failure;
    }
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
    {
        goto failure;
    }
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
    {
        goto failure;
    }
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
    {
        goto failure;
    }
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

/* Narrowing BitsPerSample only shortens the recorded length of the
 * ColorMap; the 256 entries allocated for BitsPerSample=8 are still there.
 * Widening back to 8 must therefore restore the whole original map rather
 * than cancel it. */
static int test_colormap_restored_by_widening(void)
{
    TIFF *tif;
    TIFFErrorHandler warnHandler;
    const uint16_t *cm[3];
    int ret;
    int i;
    int l;

    tif = TIFFOpen(filename, "w");
    if (tif == NULL)
    {
        fprintf(stderr, "Can't create %s.\n", filename);
        return 1;
    }
    if (write_basic_tags(tif, FINAL_BPS, PHOTOMETRIC_PALETTE))
    {
        goto failure;
    }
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
    ret = TIFFSetField(tif, TIFFTAG_BITSPERSAMPLE, NARROW_BPS) &&
          TIFFSetField(tif, TIFFTAG_BITSPERSAMPLE, FINAL_BPS);
    TIFFSetWarningHandler(warnHandler);
    if (!ret)
    {
        fprintf(stderr, "Can't change BitsPerSample to %d and back to %d.\n",
                NARROW_BPS, FINAL_BPS);
        goto failure;
    }
    if (!TIFFGetField(tif, TIFFTAG_COLORMAP, &cm[0], &cm[1], &cm[2]))
    {
        fprintf(stderr,
                "ColorMap of %d entries did not survive BitsPerSample "
                "changing to %d and back to %d.\n",
                FINAL_COUNT, NARROW_BPS, FINAL_BPS);
        goto failure;
    }
    for (i = 0; i < 3; i++)
    {
        for (l = 0; l < FINAL_COUNT; l++)
        {
            if (cm[i][l] != final_map[i][l])
            {
                fprintf(stderr,
                        "Restored ColorMap plane %d entry %d is %u, expected "
                        "%u.\n",
                        i, l, cm[i][l], final_map[i][l]);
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

static int warning_count;

static int count_warnings(TIFF *tif, void *user_data, const char *module,
                          const char *fmt, va_list ap)
{
    (void)tif;
    (void)user_data;
    (void)ap;
    fprintf(stderr, "warning: %s: %s\n", module ? module : "(null)", fmt);
    warning_count++;
    return 1;
}

/* Decode a 16- or 32-bit value stored in the byte order of the file. */
static uint16_t get16(int big_endian, const unsigned char *p)
{
    return big_endian ? (uint16_t)((p[0] << 8) | p[1])
                      : (uint16_t)((p[1] << 8) | p[0]);
}

static uint32_t get32(int big_endian, const unsigned char *p)
{
    return big_endian ? ((uint32_t)p[0] << 24 | (uint32_t)p[1] << 16 |
                         (uint32_t)p[2] << 8 | (uint32_t)p[3])
                      : ((uint32_t)p[3] << 24 | (uint32_t)p[2] << 16 |
                         (uint32_t)p[1] << 8 | (uint32_t)p[0]);
}

/* Find @p tag in the first IFD of the classic TIFF file @p path and return
 * the count recorded in its entry through @p countp.  The file is parsed by
 * hand so that the check sees what was written, not what libtiff makes of
 * it when reading.  Returns 0 on success, 1 if the file cannot be parsed or
 * the tag is not there. */
static int read_first_ifd_tag_count(const char *path, uint16_t tag,
                                    uint32_t *countp)
{
    FILE *fp;
    unsigned char hdr[8];
    unsigned char entry[12];
    unsigned char buf[2];
    int big_endian;
    uint32_t offset;
    uint16_t nentries;
    uint16_t n;
    int ret = 1;

    fp = fopen(path, "rb");
    if (fp == NULL)
    {
        return 1;
    }
    if (fread(hdr, 1, sizeof(hdr), fp) != sizeof(hdr))
    {
        goto done;
    }
    if (hdr[0] == 'I' && hdr[1] == 'I')
    {
        big_endian = 0;
    }
    else if (hdr[0] == 'M' && hdr[1] == 'M')
    {
        big_endian = 1;
    }
    else
    {
        goto done;
    }
    if (get16(big_endian, hdr + 2) != 42) /* classic TIFF only */
    {
        goto done;
    }
    offset = get32(big_endian, hdr + 4);
    if (fseek(fp, (long)offset, SEEK_SET) != 0 ||
        fread(buf, 1, sizeof(buf), fp) != sizeof(buf))
    {
        goto done;
    }
    nentries = get16(big_endian, buf);
    for (n = 0; n < nentries; n++)
    {
        if (fread(entry, 1, sizeof(entry), fp) != sizeof(entry))
        {
            goto done;
        }
        if (get16(big_endian, entry) == tag)
        {
            *countp = get32(big_endian, entry + 4);
            ret = 0;
            goto done;
        }
    }

done:
    fclose(fp);
    return ret;
}

/* A ColorMap narrowed from BitsPerSample=8 to 4 has to be written with the
 * 3*16 entries that BitsPerSample=4 calls for, so that reading the file
 * back sees a ColorMap consistent with the directory. */
static int test_narrowed_colormap_on_disk(void)
{
    TIFF *tif;
    TIFFOpenOptions *opts;
    TIFFErrorHandler warnHandler;
    unsigned char buf[4];
    uint32_t row;
    uint32_t count = 0;
    int ret;

    tif = TIFFOpen(filename, "w");
    if (tif == NULL)
    {
        fprintf(stderr, "Can't create %s.\n", filename);
        return 1;
    }
    if (write_basic_tags(tif, FINAL_BPS, PHOTOMETRIC_PALETTE))
    {
        goto failure;
    }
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

    /* TIFFOpenExt() reads the first directory, so any complaint about the
     * ColorMap comes through the handler. */
    opts = TIFFOpenOptionsAlloc();
    if (opts == NULL)
    {
        fprintf(stderr, "Can't allocate TIFFOpenOptions.\n");
        unlink(filename);
        return 1;
    }
    TIFFOpenOptionsSetWarningHandlerExtR(opts, count_warnings, NULL);
    warning_count = 0;
    tif = TIFFOpenExt(filename, "r", opts);
    TIFFOpenOptionsFree(opts);
    if (tif == NULL)
    {
        fprintf(stderr, "Can't open %s for reading.\n", filename);
        unlink(filename);
        return 1;
    }
    if (warning_count != 0)
    {
        fprintf(stderr,
                "%d warning(s) reading back a ColorMap narrowed to "
                "BitsPerSample=%d.\n",
                warning_count, NARROW_BPS);
        goto failure;
    }
    TIFFClose(tif);

    if (read_first_ifd_tag_count(filename, TIFFTAG_COLORMAP, &count))
    {
        fprintf(stderr, "Can't find the ColorMap entry in %s.\n", filename);
        unlink(filename);
        return 1;
    }
    if (count != 3 * NARROW_COUNT)
    {
        fprintf(stderr,
                "ColorMap narrowed to BitsPerSample=%d was written with %u "
                "values, expected %d.\n",
                NARROW_BPS, count, 3 * NARROW_COUNT);
        unlink(filename);
        return 1;
    }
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
    {
        goto failure;
    }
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
    if (!TIFFGetField(tif, TIFFTAG_TRANSFERFUNCTION, &r, &g, &b) || r == NULL ||
        g == NULL || b == NULL)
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
    {
        goto failure;
    }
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
    failed |= test_colormap_restored_by_widening();
    failed |= test_narrowed_colormap_on_disk();
    failed |= test_incomplete_transferfunction_is_refused();
    failed |= test_colormap_roundtrip();

    if (failed)
    {
        return 1;
    }

    fprintf(stderr, "-------- Test finished OK ----------\n");
    return 0;
}
