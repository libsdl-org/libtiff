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
 * TIFFReadFromUserBuffer() must reject a nonpositive input size. It used to
 * accept it and then decode the strip with the byte count declared in the
 * file, reading beyond the caller's input buffer.
 *
 * This is checked for a stripped and a tiled file. A rejected call must not
 * write to the output buffer, and must leave the handle usable: a following
 * TIFFReadEncodedStrip() or TIFFReadEncodedTile() has to return the right
 * data, both on a newly opened handle and after an earlier read. Each file
 * is also opened without memory mapping, where the reads load the data into
 * the handle's raw data buffer. The reads pass a size of -1, which bypasses
 * the direct read of uncompressed data into the caller's buffer, so that the
 * data always goes through that raw data buffer.
 */

#include "tif_config.h"

#include <stdio.h>
#include <string.h>

#ifdef HAVE_UNISTD_H
#include <unistd.h>
#endif

#include "tiffio.h"

#define STRIPPED_NAME SOURCE_DIR "/images/minisblack-1c-8b.tiff"
#define TILED_NAME "test_user_buffer_input_size_tiled.tif"

/* An 8-bit image of 2x2 uncompressed tiles. */
#define TILE_SIZE 16
#define TILED_WIDTH (2 * TILE_SIZE)
#define TILED_HEIGHT (2 * TILE_SIZE)

#define FILL 0xAA

/* Calls TIFFReadFromUserBuffer() with insize 0 and -1. Both calls have to
 * return 0 and leave the output buffer untouched. Returns 0 on success. */
static int check_rejected(TIFF *tif, const char *layout, const char *mode)
{
    static const tmsize_t insizes[] = {0, -1};
    unsigned char input[64] = {0};
    unsigned char output[64];
    size_t i, j;
    int ret = 0;

    for (i = 0; i < sizeof(insizes) / sizeof(insizes[0]); i++)
    {
        memset(output, FILL, sizeof(output));
        if (TIFFReadFromUserBuffer(tif, 0, input, insizes[i], output,
                                   sizeof(output)) != 0)
        {
            fprintf(stderr,
                    "%s, mode %s: TIFFReadFromUserBuffer() accepted insize "
                    "%d\n",
                    layout, mode, (int)insizes[i]);
            ret = 1;
        }
        for (j = 0; j < sizeof(output); j++)
        {
            if (output[j] != FILL)
            {
                fprintf(stderr,
                        "%s, mode %s: TIFFReadFromUserBuffer() with insize "
                        "%d wrote to the output buffer\n",
                        layout, mode, (int)insizes[i]);
                ret = 1;
                break;
            }
        }
    }
    return ret;
}

static int test_stripped(const char *mode)
{
    TIFF *tif;
    TIFF *ref_tif = NULL;
    unsigned char *expected = NULL;
    unsigned char *buf = NULL;
    tmsize_t stripsize;
    int pass;
    int ret = 0;

    tif = TIFFOpen(STRIPPED_NAME, mode);
    if (tif == NULL)
    {
        fprintf(stderr, "Cannot open the test TIFF\n");
        return 1;
    }
    stripsize = TIFFStripSize(tif);
    expected = (unsigned char *)_TIFFmalloc(stripsize);
    buf = (unsigned char *)_TIFFmalloc(stripsize);
    ref_tif = TIFFOpen(STRIPPED_NAME, "r");
    if (!expected || !buf || !ref_tif ||
        TIFFReadEncodedStrip(ref_tif, 0, expected, stripsize) != stripsize)
    {
        fprintf(stderr, "Cannot read the reference strip\n");
        ret = 1;
        goto done;
    }

    /* Pass 0 starts with a newly opened handle, pass 1 after a read. */
    for (pass = 0; pass < 2; pass++)
    {
        ret |= check_rejected(tif, "strip", mode);
        memset(buf, 0, (size_t)stripsize);
        if (TIFFReadEncodedStrip(tif, 0, buf, (tmsize_t)(-1)) != stripsize ||
            memcmp(buf, expected, (size_t)stripsize) != 0)
        {
            fprintf(stderr,
                    "strip, mode %s: TIFFReadEncodedStrip() after a rejected "
                    "TIFFReadFromUserBuffer() failed (pass %d)\n",
                    mode, pass);
            ret = 1;
        }
    }

done:
    if (ref_tif)
    {
        TIFFClose(ref_tif);
    }
    if (expected)
    {
        _TIFFfree(expected);
    }
    if (buf)
    {
        _TIFFfree(buf);
    }
    TIFFClose(tif);
    return ret;
}

static unsigned char tile_pixel(uint32_t tile, uint32_t i)
{
    return (unsigned char)(tile * 64 + i * 7);
}

static int create_tiled(void)
{
    unsigned char tilebuf[TILE_SIZE * TILE_SIZE];
    uint32_t tile, i;
    TIFF *tif = TIFFOpen(TILED_NAME, "w");
    if (!tif)
    {
        return 1;
    }
    if (!TIFFSetField(tif, TIFFTAG_IMAGEWIDTH, TILED_WIDTH) ||
        !TIFFSetField(tif, TIFFTAG_IMAGELENGTH, TILED_HEIGHT) ||
        !TIFFSetField(tif, TIFFTAG_BITSPERSAMPLE, 8) ||
        !TIFFSetField(tif, TIFFTAG_SAMPLESPERPIXEL, 1) ||
        !TIFFSetField(tif, TIFFTAG_PLANARCONFIG, PLANARCONFIG_CONTIG) ||
        !TIFFSetField(tif, TIFFTAG_PHOTOMETRIC, PHOTOMETRIC_MINISBLACK) ||
        !TIFFSetField(tif, TIFFTAG_COMPRESSION, COMPRESSION_NONE) ||
        !TIFFSetField(tif, TIFFTAG_TILEWIDTH, TILE_SIZE) ||
        !TIFFSetField(tif, TIFFTAG_TILELENGTH, TILE_SIZE))
    {
        goto failure;
    }
    for (tile = 0; tile < 4; tile++)
    {
        for (i = 0; i < sizeof(tilebuf); i++)
        {
            tilebuf[i] = tile_pixel(tile, i);
        }
        if (TIFFWriteEncodedTile(tif, tile, tilebuf, sizeof(tilebuf)) !=
            (tmsize_t)sizeof(tilebuf))
        {
            goto failure;
        }
    }
    TIFFClose(tif);
    return 0;

failure:
    TIFFClose(tif);
    return 1;
}

static int test_tiled(const char *mode)
{
    unsigned char buf[TILE_SIZE * TILE_SIZE];
    TIFF *tif;
    uint32_t tile, i;
    int ret = 0;

    tif = TIFFOpen(TILED_NAME, mode);
    if (tif == NULL)
    {
        fprintf(stderr, "Cannot open %s\n", TILED_NAME);
        return 1;
    }

    /* Tile 0 starts with a newly opened handle, the others follow a read. */
    for (tile = 0; tile < 4; tile++)
    {
        ret |= check_rejected(tif, "tile", mode);
        memset(buf, 0, sizeof(buf));
        if (TIFFReadEncodedTile(tif, tile, buf, (tmsize_t)(-1)) !=
            (tmsize_t)sizeof(buf))
        {
            fprintf(stderr,
                    "tile, mode %s: TIFFReadEncodedTile() of tile %u after a "
                    "rejected TIFFReadFromUserBuffer() failed\n",
                    mode, tile);
            ret = 1;
            continue;
        }
        for (i = 0; i < sizeof(buf); i++)
        {
            if (buf[i] != tile_pixel(tile, i))
            {
                fprintf(stderr,
                        "tile, mode %s: TIFFReadEncodedTile() of tile %u "
                        "after a rejected TIFFReadFromUserBuffer() returned "
                        "wrong data\n",
                        mode, tile);
                ret = 1;
                break;
            }
        }
    }

    TIFFClose(tif);
    return ret;
}

int main(void)
{
    /* "m": no memory mapping, so the reads use tif_rawdata. */
    static const char *const modes[] = {"r", "rm"};
    size_t i;
    int ret = 0;

    if (create_tiled() != 0)
    {
        fprintf(stderr, "Cannot create %s\n", TILED_NAME);
        unlink(TILED_NAME);
        return 1;
    }
    for (i = 0; i < sizeof(modes) / sizeof(modes[0]); i++)
    {
        ret |= test_stripped(modes[i]);
        ret |= test_tiled(modes[i]);
    }
    unlink(TILED_NAME);
    return ret;
}
