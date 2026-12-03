/*
 * Copyright (c) 2026, Doron Gal
 *
 * Permission to use, copy, modify, distribute, and sell this software and
 * its documentation for any purpose is hereby granted without fee, provided
 * that the above copyright notice appear in all copies and that both that
 * copyright notice and this permission notice appear in supporting
 * documentation, and that the name of Doron Gal not be used in advertising or
 * publicity pertaining to distribution of the software without specific,
 * written prior permission.  Doron Gal makes no representations about the
 * suitability of this software for any purpose.  It is provided "as is"
 * without express or implied warranty.
 */

/*
 * Regression test for tiffmedian input sample layout handling.
 *
 * tiffmedian accepts RGB images with BitsPerSample 8 or 16 and
 * SamplesPerPixel >= 3, but its three scanline loops read exactly three
 * bytes per pixel:
 *  - with extra samples (e.g. RGBA) the pixel stride is wrong and every
 *    pixel after the first is built from the wrong bytes;
 *  - with 16-bit samples the bytes of a sample are treated as separate
 *    samples.
 * Either way the tool silently writes a palette image that does not match
 * the input.
 *
 * Cells:
 *  - control: 8-bit RGB (3 samples), plain and -f dither: the palette output
 *    must reproduce the four quadrant colours;
 *  - 8-bit RGBA (4 samples), plain and -f: the extra sample must be skipped;
 *  - 16-bit RGB: must be refused with exit status EXIT_FAILURE, not converted
 *    into garbage.
 */

#include "tif_config.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#ifndef _WIN32
#include <sys/wait.h>
#endif

#include <tiffio.h>

#define SIZE 16

#ifndef TIFFMEDIAN_PATH
#define TIFFMEDIAN_PATH "tiffmedian"
#endif

static int test_failed = 0;

static const unsigned char quad_colors[4][3] = {
    {255, 0, 0}, {0, 255, 0}, {0, 0, 255}, {255, 255, 0}};

static const unsigned char *quad_color(uint32_t x, uint32_t y)
{
    return quad_colors[(y >= SIZE / 2 ? 2 : 0) + (x >= SIZE / 2 ? 1 : 0)];
}

static int write_input(const char *path, unsigned int bps, unsigned int spp)
{
    TIFF *tif = TIFFOpen(path, "w");
    unsigned int bytes = bps / 8;
    unsigned char *row;
    uint32_t x, y;
    unsigned int s;
    uint16_t extra = EXTRASAMPLE_UNASSALPHA;

    if (tif == NULL)
    {
        return 0;
    }
    TIFFSetField(tif, TIFFTAG_IMAGEWIDTH, SIZE);
    TIFFSetField(tif, TIFFTAG_IMAGELENGTH, SIZE);
    TIFFSetField(tif, TIFFTAG_BITSPERSAMPLE, bps);
    TIFFSetField(tif, TIFFTAG_SAMPLESPERPIXEL, spp);
    TIFFSetField(tif, TIFFTAG_PLANARCONFIG, PLANARCONFIG_CONTIG);
    TIFFSetField(tif, TIFFTAG_PHOTOMETRIC, PHOTOMETRIC_RGB);
    TIFFSetField(tif, TIFFTAG_ROWSPERSTRIP, SIZE);
    if (spp > 3)
    {
        TIFFSetField(tif, TIFFTAG_EXTRASAMPLES, 1, &extra);
    }
    row = (unsigned char *)calloc((size_t)SIZE * spp, bytes);
    if (row == NULL)
    {
        TIFFClose(tif);
        return 0;
    }
    for (y = 0; y < SIZE; y++)
    {
        for (x = 0; x < SIZE; x++)
        {
            const unsigned char *c = quad_color(x, y);
            for (s = 0; s < spp; s++)
            {
                unsigned char v = (s < 3) ? c[s] : 128;
                unsigned char *p = row + ((size_t)x * spp + s) * bytes;
                p[0] = v;
                if (bytes == 2)
                {
                    p[1] = v;
                }
            }
        }
        if (TIFFWriteScanline(tif, row, y, 0) < 0)
        {
            free(row);
            TIFFClose(tif);
            return 0;
        }
    }
    free(row);
    TIFFClose(tif);
    return 1;
}

static int near_color(unsigned int colormap16, unsigned int expected8)
{
    unsigned int v = (colormap16 * 255u) / 65535u;
    unsigned int d = v > expected8 ? v - expected8 : expected8 - v;
    return d <= 16;
}

/* verify the first nrows rows of the palette image reproduce the quadrant
 * colours (error diffusion with -f only keeps the first row exact) */
static int check_output(const char *path, const char *label, uint32_t nrows)
{
    TIFF *tif = TIFFOpen(path, "r");
    uint16_t *cr, *cg, *cb;
    uint16_t photo = 0, bps = 0;
    unsigned char *row;
    uint32_t x, y;
    int ok = 1;

    if (tif == NULL)
    {
        fprintf(stderr, "%s: can not open tiffmedian output\n", label);
        return 0;
    }
    TIFFGetField(tif, TIFFTAG_PHOTOMETRIC, &photo);
    TIFFGetField(tif, TIFFTAG_BITSPERSAMPLE, &bps);
    if (photo != PHOTOMETRIC_PALETTE || bps != 8 ||
        !TIFFGetField(tif, TIFFTAG_COLORMAP, &cr, &cg, &cb))
    {
        fprintf(stderr, "%s: output is not an 8-bit palette image\n", label);
        TIFFClose(tif);
        return 0;
    }
    row = (unsigned char *)malloc((size_t)TIFFScanlineSize(tif));
    if (row == NULL)
    {
        TIFFClose(tif);
        return 0;
    }
    for (y = 0; y < nrows && ok; y++)
    {
        if (TIFFReadScanline(tif, row, y, 0) < 0)
        {
            ok = 0;
            break;
        }
        for (x = 0; x < SIZE; x++)
        {
            const unsigned char *c = quad_color(x, y);
            unsigned int i = row[x];
            if (!near_color(cr[i], c[0]) || !near_color(cg[i], c[1]) ||
                !near_color(cb[i], c[2]))
            {
                fprintf(stderr,
                        "%s: pixel (%u,%u) palette index %u does not "
                        "reproduce input colour (%u,%u,%u)\n",
                        label, (unsigned)x, (unsigned)y, i, c[0], c[1], c[2]);
                ok = 0;
                break;
            }
        }
    }
    free(row);
    TIFFClose(tif);
    return ok;
}

/*
 * Run tiffmedian and return its exit status, or -1 if it could not be run or
 * did not exit normally.  The input and output names are fixed and need no
 * quoting, and no redirection is used, so that the command line is
 * interpreted the same way by a POSIX shell and by cmd.exe.
 */
static int run_tiffmedian(const char *opt, const char *in, const char *out)
{
    char cmd[1024];
    int status;
    snprintf(cmd, sizeof(cmd), "\"%s\" %s %s %s", TIFFMEDIAN_PATH, opt, in,
             out);
    status = system(cmd);
    if (status == -1)
    {
        return -1;
    }
#ifdef _WIN32
    return status;
#else
    if (!WIFEXITED(status))
    {
        return -1;
    }
    return WEXITSTATUS(status);
#endif
}

static void expect_converted(const char *label, unsigned int spp,
                             const char *opt)
{
    const char *in = "test_tiffmedian_in.tif";
    const char *out = "test_tiffmedian_out.tif";
    remove(out);
    if (!write_input(in, 8, spp))
    {
        fprintf(stderr, "%s: can not write input\n", label);
        test_failed++;
        return;
    }
    if (run_tiffmedian(opt, in, out) != 0)
    {
        fprintf(stderr, "%s: tiffmedian failed\n", label);
        test_failed++;
    }
    else if (!check_output(out, label, opt[0] == '-' ? 1 : SIZE))
    {
        test_failed++;
    }
    else
    {
        printf("PASS: %s\n", label);
    }
    remove(in);
    remove(out);
}

int main(void)
{
    const char *in = "test_tiffmedian_in.tif";
    const char *out = "test_tiffmedian_out.tif";

    expect_converted("control 8-bit RGB", 3, "");
    expect_converted("control 8-bit RGB -f", 3, "-f");
    expect_converted("8-bit RGBA", 4, "");
    expect_converted("8-bit RGBA -f", 4, "-f");

    /* 16-bit input must be refused, not silently mis-converted */
    remove(out);
    if (!write_input(in, 16, 3))
    {
        test_failed++;
    }
    else
    {
        int status = run_tiffmedian("", in, out);
        if (status != EXIT_FAILURE)
        {
            fprintf(stderr,
                    "16-bit RGB: expected tiffmedian to exit with status %d, "
                    "got %d\n",
                    EXIT_FAILURE, status);
            test_failed++;
        }
        else
        {
            printf("PASS: 16-bit RGB refused\n");
        }
    }
    remove(in);
    remove(out);

    return test_failed ? 1 : 0;
}
