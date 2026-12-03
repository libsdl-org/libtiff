/*
 * Copyright (c) 2026, Nexory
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
 * Test that the decoders clear the part of the caller buffer that they did
 * not write when the strip is truncated.
 *
 * The compressed first strip is cut at every length and read with
 * TIFFReadEncodedStrip() into two buffers that are pre-filled with 0xAA and
 * 0x55. A byte that the decoder did not write keeps its fill byte, so the two
 * results differ in exactly those bytes. That does not depend on what the image
 * contains or on how much of it was decoded.
 *
 * It does not tell a cleared byte from one that was filled with something
 * else, so the result is also compared with the decoding of the intact strip:
 * after the first row that differs from it, nothing but zeros may follow.
 */

#include "tif_config.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#ifdef HAVE_UNISTD_H
#include <unistd.h>
#endif

#include "tiffio.h"

#define FULL_NAME "test_clear_unwritten_buffer_full.tif"
#define TRUNC_NAME "test_clear_unwritten_buffer_trunc.tif"

typedef struct
{
    const char *name;
    uint16_t compression;
    uint16_t photometric;
    uint16_t bps;
    uint16_t spp;
    uint32_t width;
    uint32_t length;
    uint32_t rowsperstrip;
    uint32_t group3options; /* 0 when not used */
    uint32_t faxmode;       /* 0 when not used */
    int datafmt;            /* SGILOGDATAFMT_*, or -1 when not used */
    size_t bytes_per_row;   /* size of a row in the buffer of the caller */
    const char *src;        /* file to take the compressed strip from, or NULL
                               to compress generated data */
} TestCase;

static const TestCase cases[] = {
    /* Two strips: a single uncompressed strip with a short byte count is
     * corrected when the directory is read. */
    {"none", COMPRESSION_NONE, PHOTOMETRIC_MINISBLACK, 8, 1, 64, 16, 8, 0, 0,
     -1, 64, NULL},
    {"fax4", COMPRESSION_CCITTFAX4, PHOTOMETRIC_MINISWHITE, 1, 1, 64, 32, 32, 0,
     0, -1, 8, NULL},
    {"fax3-1d", COMPRESSION_CCITTFAX3, PHOTOMETRIC_MINISWHITE, 1, 1, 64, 32, 32,
     0, 0, -1, 8, NULL},
    {"fax3-1d-noeol", COMPRESSION_CCITTFAX3, PHOTOMETRIC_MINISWHITE, 1, 1, 64,
     32, 32, 0, FAXMODE_NOEOL, -1, 8, NULL},
    {"fax3-2d", COMPRESSION_CCITTFAX3, PHOTOMETRIC_MINISWHITE, 1, 1, 64, 32, 32,
     GROUP3OPT_2DENCODING, 0, -1, 8, NULL},
    {"fax3-2d-noeol", COMPRESSION_CCITTFAX3, PHOTOMETRIC_MINISWHITE, 1, 1, 64,
     32, 32, GROUP3OPT_2DENCODING, FAXMODE_NOEOL, -1, 8, NULL},
    {"fax-rle", COMPRESSION_CCITTRLE, PHOTOMETRIC_MINISWHITE, 1, 1, 64, 32, 32,
     0, 0, -1, 8, NULL},
    {"logl16", COMPRESSION_SGILOG, PHOTOMETRIC_LOGL, 16, 1, 32, 16, 16, 0, 0,
     SGILOGDATAFMT_16BIT, 64, NULL},
    {"logluv24", COMPRESSION_SGILOG24, PHOTOMETRIC_LOGLUV, 16, 3, 32, 16, 16, 0,
     0, SGILOGDATAFMT_RAW, 128, NULL},
    {"logluv32", COMPRESSION_SGILOG, PHOTOMETRIC_LOGLUV, 16, 3, 32, 16, 16, 0,
     0, SGILOGDATAFMT_RAW, 128, NULL},
    /* The first strip of this file is LZW in the old bit order, which is
     * decoded by LZWDecodeCompat(). */
    {"lzw-compat", COMPRESSION_LZW, PHOTOMETRIC_RGB, 8, 3, 512, 5, 5, 0, 0, -1,
     512 * 3, SOURCE_DIR "/images/quad-lzw-compat.tiff"},
};

static void quiet(const char *module, const char *fmt, va_list ap)
{
    (void)module;
    (void)fmt;
    (void)ap;
}

static void set_tags(TIFF *tif, const TestCase *c)
{
    TIFFSetField(tif, TIFFTAG_IMAGEWIDTH, c->width);
    TIFFSetField(tif, TIFFTAG_IMAGELENGTH, c->length);
    TIFFSetField(tif, TIFFTAG_BITSPERSAMPLE, c->bps);
    TIFFSetField(tif, TIFFTAG_SAMPLESPERPIXEL, c->spp);
    TIFFSetField(tif, TIFFTAG_PLANARCONFIG, PLANARCONFIG_CONTIG);
    TIFFSetField(tif, TIFFTAG_ROWSPERSTRIP, c->rowsperstrip);
    /* Codec specific tags have to follow the compression. */
    TIFFSetField(tif, TIFFTAG_COMPRESSION, c->compression);
    TIFFSetField(tif, TIFFTAG_PHOTOMETRIC, c->photometric);
    if (c->group3options)
    {
        TIFFSetField(tif, TIFFTAG_GROUP3OPTIONS, c->group3options);
    }
    if (c->faxmode)
    {
        TIFFSetField(tif, TIFFTAG_FAXMODE, c->faxmode);
    }
    if (c->datafmt >= 0)
    {
        TIFFSetField(tif, TIFFTAG_SGILOGDATAFMT, c->datafmt);
    }
}

/* Returns the compressed first strip, or NULL. */
static uint8_t *get_raw_strip(const TestCase *c, tmsize_t *size)
{
    const char *path = c->src ? c->src : FULL_NAME;
    TIFF *tif;
    uint8_t *raw;

    if (!c->src)
    {
        /* Pseudo random content: it does not compress well, so that the
         * compressed strip is long enough to be cut at several places. */
        size_t n = c->bytes_per_row * c->rowsperstrip;
        uint8_t *data = (uint8_t *)malloc(n);
        uint32_t state = 12345;
        size_t i;
        if (data == NULL)
        {
            return NULL;
        }
        for (i = 0; i < n; i++)
        {
            state = state * 1664525u + 1013904223u;
            data[i] = (uint8_t)(state >> 24);
            /* Runs of black and white bytes for the bilevel codecs. */
            if (c->bps == 1 && (state & 0x300) != 0)
            {
                data[i] = (state & 0x400) ? 0xFF : 0x00;
            }
        }
        tif = TIFFOpen(FULL_NAME, "w");
        if (tif == NULL)
        {
            free(data);
            return NULL;
        }
        set_tags(tif, c);
        if (TIFFWriteEncodedStrip(tif, 0, data, (tmsize_t)n) < 0)
        {
            fprintf(stderr, "%s: cannot encode the test strip\n", c->name);
            TIFFClose(tif);
            free(data);
            return NULL;
        }
        TIFFClose(tif);
        free(data);
    }

    tif = TIFFOpen(path, "r");
    if (tif == NULL)
    {
        fprintf(stderr, "Cannot open %s\n", path);
        return NULL;
    }
    *size = (tmsize_t)TIFFGetStrileByteCount(tif, 0);
    raw = (uint8_t *)malloc((size_t)*size);
    if (raw == NULL || TIFFReadRawStrip(tif, 0, raw, *size) != *size)
    {
        fprintf(stderr, "%s: cannot read the compressed strip\n", c->name);
        free(raw);
        raw = NULL;
    }
    TIFFClose(tif);
    return raw;
}

/* Writes the first keep bytes of the compressed strip. */
static int write_truncated(const TestCase *c, const uint8_t *raw, tmsize_t keep)
{
    TIFF *tif = TIFFOpen(TRUNC_NAME, "w");
    int ok;
    if (tif == NULL)
    {
        return 0;
    }
    set_tags(tif, c);
    ok = TIFFWriteRawStrip(tif, 0, (void *)raw, keep) == keep;
    TIFFClose(tif);
    return ok;
}

/* Reads the strip into a buffer that is filled with poison first. */
static uint8_t *read_strip(const TestCase *c, uint8_t poison, tmsize_t request,
                           tmsize_t *size, tmsize_t *ret)
{
    TIFF *tif = TIFFOpen(TRUNC_NAME, "r");
    uint8_t *buf;
    if (tif == NULL)
    {
        return NULL;
    }
    if (c->faxmode)
    {
        TIFFSetField(tif, TIFFTAG_FAXMODE, c->faxmode);
    }
    if (c->datafmt >= 0)
    {
        TIFFSetField(tif, TIFFTAG_SGILOGDATAFMT, c->datafmt);
    }
    *size = request ? request : TIFFStripSize(tif);
    buf = (uint8_t *)malloc((size_t)*size);
    if (buf != NULL)
    {
        memset(buf, poison, (size_t)*size);
        *ret = TIFFReadEncodedStrip(tif, 0, buf, *size);
    }
    TIFFClose(tif);
    return buf;
}

/* Reports the first problem of a case only, and counts the others. */
static void report(const TestCase *c, int *failures, const char *what,
                   long keep, long rawsize, long ret, long bad, long size)
{
    if (*failures == 0)
    {
        fprintf(stderr,
                "%s: strip cut to %ld of %ld bytes, read returned %ld, %ld of "
                "%ld bytes of the buffer %s\n",
                c->name, keep, rawsize, ret, bad, size, what);
    }
    (*failures)++;
}

static int run_case(const TestCase *c)
{
    int failures = 0;
    tmsize_t rawsize = 0;
    uint8_t *raw = get_raw_strip(c, &rawsize);
    uint8_t *full = NULL;
    tmsize_t fullsize = 0, fullret = 0, keep;

    if (raw == NULL)
    {
        return 1;
    }

    /* The decoding of the intact strip. */
    if (write_truncated(c, raw, rawsize))
    {
        full = read_strip(c, 0xAA, 0, &fullsize, &fullret);
    }
    if (full == NULL || fullret != fullsize)
    {
        fprintf(stderr, "%s: cannot decode the intact strip\n", c->name);
        free(full);
        free(raw);
        return 1;
    }

    /* Every length, so that the decoder gives up at every position of the
     * compressed data, not only at the ones that a few fixed cuts happen to
     * reach. */
    for (keep = 2; keep < rawsize; keep++)
    {
        tmsize_t size_a = 0, size_b = 0, ret_a = 0, ret_b = 0, i, first;
        tmsize_t not_written = 0, not_zero = 0;
        uint8_t *a, *b;

        if (!write_truncated(c, raw, keep))
        {
            fprintf(stderr, "%s: cannot write the truncated strip\n", c->name);
            failures++;
            break;
        }
        a = read_strip(c, 0xAA, 0, &size_a, &ret_a);
        b = read_strip(c, 0x55, 0, &size_b, &ret_b);
        if (a == NULL || b == NULL || size_a != fullsize || size_b != fullsize)
        {
            fprintf(stderr, "%s: cannot read the truncated strip\n", c->name);
            failures++;
            free(a);
            free(b);
            break;
        }
        for (i = 0; i < fullsize; i++)
        {
            not_written += (a[i] != b[i]);
        }
        /* The row that differs from the intact decoding is the last one that
         * can hold decoded data. */
        for (first = 0; first < fullsize && a[first] == full[first]; first++)
            ;
        /* The G3 decoders carry on after a bad code, and the rows that they
         * write then are not part of the image. */
        if (c->compression != COMPRESSION_CCITTFAX3)
        {
            for (i = first + (tmsize_t)c->bytes_per_row; i < fullsize; i++)
            {
                not_zero += (a[i] != 0);
            }
        }

        if (not_written != 0 || ret_a != ret_b)
        {
            report(c, &failures, "were not written", (long)keep, (long)rawsize,
                   (long)ret_a, (long)not_written, (long)fullsize);
        }
        else if (not_zero != 0)
        {
            report(c, &failures, "after the decoded rows are not zero",
                   (long)keep, (long)rawsize, (long)ret_a, (long)not_zero,
                   (long)fullsize);
        }
        free(a);
        free(b);
    }
    if (failures > 1)
    {
        fprintf(stderr, "%s: %d cut positions are affected\n", c->name,
                failures);
    }

    /* The CCITT and SGILog decoders refuse a request that is not a whole
     * number of rows. That is the only way to reach this error for an intact
     * strip, and nothing of the buffer is written then. */
    if ((c->bps == 1 || c->datafmt >= 0) && write_truncated(c, raw, rawsize))
    {
        tmsize_t size_a = 0, ret_a = 0, i, bad = 0;
        tmsize_t request = fullsize - 1;
        uint8_t *a = read_strip(c, 0xAA, request, &size_a, &ret_a);
        if (a == NULL || size_a != request)
        {
            fprintf(stderr, "%s: cannot read the strip\n", c->name);
            failures++;
        }
        else
        {
            for (i = 0; i < request; i++)
            {
                bad += (a[i] != 0);
            }
            if (bad != 0)
            {
                fprintf(stderr,
                        "%s: request of %ld bytes that is not a whole number "
                        "of rows, read returned %ld, %ld of the bytes of the "
                        "buffer are not zero\n",
                        c->name, (long)request, (long)ret_a, (long)bad);
                failures++;
            }
        }
        free(a);
    }
    free(full);
    free(raw);
    return failures;
}

int main(void)
{
    int failures = 0;
    size_t i;

    TIFFSetErrorHandler(quiet);
    TIFFSetWarningHandler(quiet);

    for (i = 0; i < sizeof(cases) / sizeof(cases[0]); i++)
    {
        if (!TIFFIsCODECConfigured(cases[i].compression))
        {
            continue;
        }
        failures += run_case(&cases[i]);
    }

    unlink(FULL_NAME);
    unlink(TRUNC_NAME);
    return failures ? 1 : 0;
}
