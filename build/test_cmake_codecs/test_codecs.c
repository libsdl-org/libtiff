/*
 * Round-trip a small image through each compression scheme that the
 * installed libtiff was built with.  Writing and reading every codec makes
 * the linker pull each codec, and the library it depends on, out of a
 * static libtiff.  Codecs that are not configured are skipped.
 */

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "tiffio.h"

#define WIDTH 16
#define HEIGHT 8

struct codec
{
    const char *name;
    uint16_t compression;
    uint16_t bits;    /* bits per sample */
    uint16_t samples; /* samples per pixel */
    int tolerance;    /* allowed per-sample difference (lossy codecs) */
};

static const struct codec codecs[] = {
    {"None", COMPRESSION_NONE, 8, 1, 0},
    {"LZW", COMPRESSION_LZW, 8, 1, 0},
    {"PackBits", COMPRESSION_PACKBITS, 8, 1, 0},
    {"CCITT G4", COMPRESSION_CCITTFAX4, 1, 1, 0},
    {"Deflate", COMPRESSION_ADOBE_DEFLATE, 8, 1, 0},
    {"JPEG", COMPRESSION_JPEG, 8, 1, 4},
    {"JBIG", COMPRESSION_JBIG, 1, 1, 0},
    {"LZMA", COMPRESSION_LZMA, 8, 1, 0},
    {"ZSTD", COMPRESSION_ZSTD, 8, 1, 0},
    {"WebP", COMPRESSION_WEBP, 8, 3, 0},
    {"LERC", COMPRESSION_LERC, 8, 1, 0},
};

/* Row y of the test image, in the packed layout TIFF stores. */
static void fill_row(const struct codec *c, uint32_t y, unsigned char *row,
                     size_t rowsize)
{
    size_t i;
    if (c->bits == 1)
    {
        memset(row, (y % 2) ? 0xFF : 0x00, rowsize);
        return;
    }
    for (i = 0; i < rowsize; i++)
    {
        row[i] = (unsigned char)(y * 16 + (i / c->samples) * 4);
    }
}

/* Return 0 on success, or a non-zero step number on failure.  The image
 * is written and read as a single strip: some codecs (JBIG) support only
 * whole-strip I/O, not scanline access. */
static int roundtrip(const struct codec *c, const char *path)
{
    const size_t rowsize = ((size_t)WIDTH * c->samples * c->bits + 7) / 8;
    const size_t size = rowsize * HEIGHT;
    unsigned char *image = (unsigned char *)malloc(size);
    unsigned char *back = (unsigned char *)malloc(size);
    TIFF *tif = NULL;
    uint32_t y;
    size_t i;
    int rc = 0;

    if (!image || !back)
    {
        rc = 1;
        goto done;
    }
    for (y = 0; y < HEIGHT; y++)
    {
        fill_row(c, y, image + y * rowsize, rowsize);
    }

    tif = TIFFOpen(path, "w");
    if (!tif)
    {
        rc = 2;
        goto done;
    }
    TIFFSetField(tif, TIFFTAG_IMAGEWIDTH, WIDTH);
    TIFFSetField(tif, TIFFTAG_IMAGELENGTH, HEIGHT);
    TIFFSetField(tif, TIFFTAG_BITSPERSAMPLE, c->bits);
    TIFFSetField(tif, TIFFTAG_SAMPLESPERPIXEL, c->samples);
    TIFFSetField(tif, TIFFTAG_PHOTOMETRIC,
                 c->samples == 1 ? PHOTOMETRIC_MINISBLACK : PHOTOMETRIC_RGB);
    TIFFSetField(tif, TIFFTAG_PLANARCONFIG, PLANARCONFIG_CONTIG);
    TIFFSetField(tif, TIFFTAG_ROWSPERSTRIP, HEIGHT);
    if (!TIFFSetField(tif, TIFFTAG_COMPRESSION, c->compression))
    {
        rc = 3;
        goto done;
    }
    if (c->compression == COMPRESSION_WEBP)
    {
        TIFFSetField(tif, TIFFTAG_WEBP_LOSSLESS, 1);
    }
    if (TIFFWriteEncodedStrip(tif, 0, image, (tmsize_t)size) < 0)
    {
        rc = 4;
        goto done;
    }
    TIFFClose(tif);

    tif = TIFFOpen(path, "r");
    if (!tif)
    {
        rc = 5;
        goto done;
    }
    if (TIFFReadEncodedStrip(tif, 0, back, (tmsize_t)size) != (tmsize_t)size)
    {
        rc = 6;
        goto done;
    }
    for (i = 0; i < size; i++)
    {
        if (abs((int)back[i] - (int)image[i]) > c->tolerance)
        {
            rc = 7;
            goto done;
        }
    }

done:
    if (tif)
    {
        TIFFClose(tif);
    }
    free(image);
    free(back);
    return rc;
}

int main(void)
{
    size_t i;
    int failures = 0;
    char path[64];

    printf("libtiff: %s\n", TIFFGetVersion());
    for (i = 0; i < sizeof(codecs) / sizeof(codecs[0]); i++)
    {
        const struct codec *c = &codecs[i];
        int rc;
        if (!TIFFIsCODECConfigured(c->compression))
        {
            printf("%-9s skipped (not configured)\n", c->name);
            continue;
        }
        snprintf(path, sizeof(path), "test_codecs_%u.tif",
                 (unsigned)c->compression);
        rc = roundtrip(c, path);
        if (rc)
        {
            printf("%-9s FAILED at step %d\n", c->name, rc);
            failures++;
        }
        else
        {
            printf("%-9s OK\n", c->name);
        }
        remove(path);
    }
    return failures ? EXIT_FAILURE : EXIT_SUCCESS;
}
