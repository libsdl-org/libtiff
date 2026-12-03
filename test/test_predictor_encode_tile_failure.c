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
 * Check that a failure of the per-row predictor routine in
 * PredictorEncodeTile() is reported to the caller, instead of the tile being
 * written without (or with partial) differencing.
 *
 * The floating point predictor allocates a temporary row buffer. A cumulated
 * memory allocation limit is used to make that allocation fail while the
 * earlier allocations of the write path succeed. Whenever
 * TIFFWriteEncodedTile() reports success, the tile must read back unchanged.
 */

#include "tif_config.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#ifdef HAVE_UNISTD_H
#include <unistd.h>
#endif

#include "tiffio.h"

#define TILE_SIZE 16
#define NPIXELS (TILE_SIZE * TILE_SIZE)

static const char *filename = "test_predictor_encode_tile_failure.tif";

static int silent_handler(TIFF *tif, void *user_data, const char *module,
                          const char *fmt, va_list ap)
{
    (void)tif;
    (void)user_data;
    (void)module;
    (void)fmt;
    (void)ap;
    return 1;
}

/* Returns 1 if TIFFWriteEncodedTile() succeeded, 0 if it reported an error,
 * -1 on unexpected failure. */
static int write_tile(tmsize_t limit, const float *data)
{
    TIFFOpenOptions *opts = TIFFOpenOptionsAlloc();
    TIFF *tif;
    int ret;

    if (!opts)
    {
        return -1;
    }
    TIFFOpenOptionsSetMaxCumulatedMemAlloc(opts, limit);
    TIFFOpenOptionsSetErrorHandlerExtR(opts, silent_handler, NULL);
    TIFFOpenOptionsSetWarningHandlerExtR(opts, silent_handler, NULL);
    tif = TIFFOpenExt(filename, "w", opts);
    TIFFOpenOptionsFree(opts);
    if (!tif)
    {
        return 0;
    }

    if (!TIFFSetField(tif, TIFFTAG_IMAGEWIDTH, TILE_SIZE) ||
        !TIFFSetField(tif, TIFFTAG_IMAGELENGTH, TILE_SIZE) ||
        !TIFFSetField(tif, TIFFTAG_TILEWIDTH, TILE_SIZE) ||
        !TIFFSetField(tif, TIFFTAG_TILELENGTH, TILE_SIZE) ||
        !TIFFSetField(tif, TIFFTAG_BITSPERSAMPLE, 32) ||
        !TIFFSetField(tif, TIFFTAG_SAMPLESPERPIXEL, 1) ||
        !TIFFSetField(tif, TIFFTAG_SAMPLEFORMAT, SAMPLEFORMAT_IEEEFP) ||
        !TIFFSetField(tif, TIFFTAG_PHOTOMETRIC, PHOTOMETRIC_MINISBLACK) ||
        !TIFFSetField(tif, TIFFTAG_PLANARCONFIG, PLANARCONFIG_CONTIG) ||
        !TIFFSetField(tif, TIFFTAG_COMPRESSION, COMPRESSION_LZW) ||
        !TIFFSetField(tif, TIFFTAG_PREDICTOR, PREDICTOR_FLOATINGPOINT))
    {
        TIFFClose(tif);
        return 0;
    }

    ret = TIFFWriteEncodedTile(tif, 0, (void *)data,
                               (tmsize_t)(NPIXELS * sizeof(float))) ==
                  (tmsize_t)(NPIXELS * sizeof(float))
              ? 1
              : 0;
    TIFFClose(tif);
    return ret;
}

static int tile_reads_back(const float *data)
{
    float readback[NPIXELS];
    TIFF *tif = TIFFOpen(filename, "r");
    int ok;

    if (!tif)
    {
        return 0;
    }
    ok = TIFFReadEncodedTile(tif, 0, readback, (tmsize_t)sizeof(readback)) ==
             (tmsize_t)sizeof(readback) &&
         memcmp(readback, data, sizeof(readback)) == 0;
    TIFFClose(tif);
    return ok;
}

int main(void)
{
    float data[NPIXELS];
    tmsize_t lo = 1, hi = 16 * 1024 * 1024, limit;
    int i;

    for (i = 0; i < NPIXELS; i++)
    {
        data[i] = (float)i * 1.25f + 0.5f;
    }

    /* Sanity check: without a memory limit the tile round-trips. */
    if (write_tile(0, data) != 1 || !tile_reads_back(data))
    {
        fprintf(stderr, "unrestricted write/read failed\n");
        unlink(filename);
        return 1;
    }

    /* Find the smallest cumulated limit for which the write reports success.
     */
    if (write_tile(hi, data) != 1)
    {
        fprintf(stderr, "write failed with a large limit\n");
        unlink(filename);
        return 1;
    }
    while (lo < hi)
    {
        tmsize_t mid = lo + (hi - lo) / 2;
        int r = write_tile(mid, data);
        if (r < 0)
        {
            unlink(filename);
            return 1;
        }
        if (r == 1)
        {
            hi = mid;
        }
        else
        {
            lo = mid + 1;
        }
    }

    /* Around that threshold, every write that reports success must have
     * produced a correctly predicted tile. */
    for (limit = lo; limit < lo + 512; limit++)
    {
        int r = write_tile(limit, data);
        if (r < 0)
        {
            unlink(filename);
            return 1;
        }
        if (r == 1 && !tile_reads_back(data))
        {
            fprintf(stderr,
                    "TIFFWriteEncodedTile() reported success with a "
                    "cumulated limit of %ld, but the tile does not read "
                    "back correctly\n",
                    (long)limit);
            unlink(filename);
            return 1;
        }
    }

    unlink(filename);
    return 0;
}
