/*
 * Test col_offset handling for packed subsampled YCbCr images in
 * TIFFRGBAImageGet().  A column offset that does not start a YCbCr sampling
 * block cannot be represented by the packed put routines: it used to make
 * them read past the end of the decoded strip or tile buffer, and later to
 * return pixels shifted to the start of the block.
 *
 * The test writes small 2x2- and 2x1-subsampled YCbCr images in both tiled
 * and stripped form, then checks that an offset inside a sampling block is
 * rejected, and that an aligned column offset is accepted and returns the
 * same pixels as a read without an offset.
 */

#include "tif_config.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "tiffio.h"

#define WIDTH 240
#define HEIGHT 224

static void quiet_error_handler(const char *module, const char *fmt, va_list ap)
{
    (void)module;
    (void)fmt;
    (void)ap;
}

static int write_image(const char *name, int tiled, uint16_t hsub,
                       uint16_t vsub)
{
    TIFF *tif;
    unsigned char *buf;
    uint32_t blocks_x = ((uint32_t)WIDTH + hsub - 1U) / hsub;
    uint32_t blocks_y = ((uint32_t)HEIGHT + vsub - 1U) / vsub;
    size_t size = (size_t)blocks_x * blocks_y * (size_t)(hsub * vsub + 2);
    size_t i;
    int ok = 0;

    tif = TIFFOpen(name, "w");
    if (tif == NULL)
    {
        return 0;
    }

    TIFFSetField(tif, TIFFTAG_IMAGEWIDTH, WIDTH);
    TIFFSetField(tif, TIFFTAG_IMAGELENGTH, HEIGHT);
    TIFFSetField(tif, TIFFTAG_BITSPERSAMPLE, 8);
    TIFFSetField(tif, TIFFTAG_SAMPLESPERPIXEL, 3);
    TIFFSetField(tif, TIFFTAG_PLANARCONFIG, PLANARCONFIG_CONTIG);
    TIFFSetField(tif, TIFFTAG_PHOTOMETRIC, PHOTOMETRIC_YCBCR);
    TIFFSetField(tif, TIFFTAG_YCBCRSUBSAMPLING, hsub, vsub);
    TIFFSetField(tif, TIFFTAG_COMPRESSION, COMPRESSION_NONE);
    if (tiled)
    {
        TIFFSetField(tif, TIFFTAG_TILEWIDTH, WIDTH);
        TIFFSetField(tif, TIFFTAG_TILELENGTH, HEIGHT);
    }
    else
    {
        TIFFSetField(tif, TIFFTAG_ROWSPERSTRIP, HEIGHT);
    }

    buf = (unsigned char *)malloc(size);
    if (buf == NULL)
    {
        TIFFClose(tif);
        return 0;
    }
    for (i = 0; i < size; i++)
    {
        buf[i] = (unsigned char)(i * 7 + 3);
    }

    if (tiled)
    {
        ok =
            TIFFWriteEncodedTile(tif, 0, buf, (tmsize_t)size) == (tmsize_t)size;
    }
    else
    {
        ok = TIFFWriteEncodedStrip(tif, 0, buf, (tmsize_t)size) ==
             (tmsize_t)size;
    }

    free(buf);
    TIFFClose(tif);
    return ok;
}

static int check_image(const char *name, uint16_t hsub)
{
    TIFF *tif;
    TIFFRGBAImage img;
    uint32_t *raster;
    uint32_t *ref;
    uint32_t x, y;
    char emsg[1024] = "";
    int ok = 1;

    tif = TIFFOpen(name, "r");
    if (tif == NULL)
    {
        return 0;
    }

    if (!TIFFRGBAImageBegin(&img, tif, 1, emsg))
    {
        fprintf(stderr, "%s: TIFFRGBAImageBegin failed: %s\n", name, emsg);
        TIFFClose(tif);
        return 0;
    }

    img.req_orientation = ORIENTATION_TOPLEFT;
    img.row_offset = 0;
    raster = (uint32_t *)_TIFFmalloc((tmsize_t)WIDTH * HEIGHT *
                                     (tmsize_t)sizeof(uint32_t));
    ref = (uint32_t *)_TIFFmalloc((tmsize_t)WIDTH * HEIGHT *
                                  (tmsize_t)sizeof(uint32_t));
    if (raster == NULL || ref == NULL)
    {
        _TIFFfree(raster);
        _TIFFfree(ref);
        TIFFRGBAImageEnd(&img);
        TIFFClose(tif);
        return 0;
    }

    /* Reference read without an offset. */
    img.col_offset = 0;
    if (TIFFRGBAImageGet(&img, ref, WIDTH, HEIGHT) != 1)
    {
        fprintf(stderr, "%s: read without col_offset failed\n", name);
        ok = 0;
        goto cleanup;
    }

    /* A column offset in the middle of a sampling block is not representable
     * and must be rejected instead of overreading the buffer or returning
     * shifted pixels. */
    img.col_offset = 1;
    if (TIFFRGBAImageGet(&img, raster, WIDTH, HEIGHT) != 0)
    {
        fprintf(stderr, "%s: unaligned col_offset was not rejected\n", name);
        ok = 0;
        goto cleanup;
    }

    /* Starting at the next sampling block is fine and must still work. */
    img.col_offset = hsub;
    memset(raster, 0, (size_t)WIDTH * HEIGHT * sizeof(uint32_t));
    if (TIFFRGBAImageGet(&img, raster, WIDTH, HEIGHT) != 1)
    {
        fprintf(stderr, "%s: aligned col_offset was rejected\n", name);
        ok = 0;
        goto cleanup;
    }
    for (y = 0; ok && y < HEIGHT; y++)
    {
        for (x = 0; x < (uint32_t)(WIDTH - hsub); x++)
        {
            if (raster[y * WIDTH + x] != ref[y * WIDTH + x + hsub])
            {
                fprintf(stderr,
                        "%s: pixel (%u, %u) differs with col_offset %u\n", name,
                        (unsigned)x, (unsigned)y, (unsigned)hsub);
                ok = 0;
                break;
            }
        }
    }

cleanup:
    _TIFFfree(raster);
    _TIFFfree(ref);
    TIFFRGBAImageEnd(&img);
    TIFFClose(tif);
    return ok;
}

int main(void)
{
    static const uint16_t subsampling[][2] = {{2, 2}, {2, 1}};
    const char *tile_name = "test_RGBAImageYCbCrOffsets_tile.tif";
    const char *strip_name = "test_RGBAImageYCbCrOffsets_strip.tif";
    size_t i;
    int ok = 1;

    TIFFSetErrorHandler(quiet_error_handler);
    TIFFSetWarningHandler(quiet_error_handler);

    for (i = 0; i < sizeof(subsampling) / sizeof(subsampling[0]); i++)
    {
        uint16_t hsub = subsampling[i][0];
        uint16_t vsub = subsampling[i][1];

        if (!write_image(tile_name, 1, hsub, vsub) ||
            !check_image(tile_name, hsub))
        {
            fprintf(stderr, "failed for tiled %ux%u subsampling\n",
                    (unsigned)hsub, (unsigned)vsub);
            ok = 0;
        }
        if (!write_image(strip_name, 0, hsub, vsub) ||
            !check_image(strip_name, hsub))
        {
            fprintf(stderr, "failed for stripped %ux%u subsampling\n",
                    (unsigned)hsub, (unsigned)vsub);
            ok = 0;
        }
    }

    remove(tile_name);
    remove(strip_name);
    return ok ? 0 : 1;
}
