/* $Id$ */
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
 * Regression test for tiffcp copy paths on separate-planar images with
 * multi-byte samples (BitsPerSample > 8).
 *
 * tiffcp's separate-planar buffer paths assumed bytes-per-sample == 1:
 *  - readSeparateStripsIntoBuffer() advanced the output pointer by spp bytes
 *    per byte read instead of spp*bytes_per_sample per sample;
 *  - writeBufferToSeparateStrips() computed the contig row stride as
 *    imagewidth*spp (bytes) and the per-sample offset as s (bytes);
 *  - writeBufferToSeparateTiles() computed the per-sample offset as s (bytes).
 *
 * For 8-bit images these coincide with the correct values; for 16-bit
 * separate-planar images the converted output is silently corrupted.
 *
 * The test writes deterministic separate-planar reference images (16-bit and
 * an 8-bit control), runs the tiffcp conversions that exercise the three
 * sites, and compares the pixel data of each output against the reference.
 */

#include "tif_config.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include <tiffio.h>

#define WIDTH 64
#define HEIGHT 64
#define SPP 3

#ifndef TIFFCP_PATH
#define TIFFCP_PATH "tiffcp"
#endif

static int test_failed = 0;

/* sample value at (sample, x, y): fits in both 8 and 16 bits */
static unsigned int pattern_value(unsigned int s, unsigned int x,
                                  unsigned int y, unsigned int bps)
{
    if (bps == 8)
        return (s * 85 + y * 3 + x * 5) & 0xFF;
    return (s + 1) * 1000 + y * WIDTH + x;
}

/* Write a separate-planar uncompressed image with a deterministic pattern. */
static int write_reference(const char *path, int tiled, unsigned int bps,
                           unsigned int rowsperstrip)
{
    TIFF *tif = TIFFOpen(path, "w");
    uint32_t x, y;
    tsample_t s;
    unsigned int bytes_per_sample = bps / 8;
    size_t planerowsize = (size_t)WIDTH * bytes_per_sample;

    if (tif == NULL)
    {
        fprintf(stderr, "can not create %s\n", path);
        return 0;
    }
    TIFFSetField(tif, TIFFTAG_IMAGEWIDTH, WIDTH);
    TIFFSetField(tif, TIFFTAG_IMAGELENGTH, HEIGHT);
    TIFFSetField(tif, TIFFTAG_BITSPERSAMPLE, bps);
    TIFFSetField(tif, TIFFTAG_SAMPLESPERPIXEL, SPP);
    TIFFSetField(tif, TIFFTAG_PLANARCONFIG, PLANARCONFIG_SEPARATE);
    TIFFSetField(tif, TIFFTAG_PHOTOMETRIC, PHOTOMETRIC_RGB);
    TIFFSetField(tif, TIFFTAG_ORIENTATION, ORIENTATION_TOPLEFT);
    if (tiled)
    {
        TIFFSetField(tif, TIFFTAG_TILEWIDTH, 32);
        TIFFSetField(tif, TIFFTAG_TILELENGTH, 32);
    }
    else
    {
        TIFFSetField(tif, TIFFTAG_ROWSPERSTRIP, rowsperstrip);
    }

    for (s = 0; s < SPP; s++)
    {
        unsigned char *plane =
            (unsigned char *)malloc((size_t)WIDTH * HEIGHT * bytes_per_sample);
        if (plane == NULL)
        {
            TIFFClose(tif);
            return 0;
        }
        for (y = 0; y < HEIGHT; y++)
        {
            for (x = 0; x < WIDTH; x++)
            {
                unsigned int v = pattern_value(s, x, y, bps);
                unsigned char *p =
                    plane + ((size_t)y * WIDTH + x) * bytes_per_sample;
                if (bytes_per_sample == 1)
                    p[0] = (unsigned char)v;
                else
                {
                    p[0] = (unsigned char)(v & 0xFF);
                    p[1] = (unsigned char)((v >> 8) & 0xFF);
                }
            }
        }
        if (tiled)
        {
            uint32_t tilex, tiley;
            for (tiley = 0; tiley < HEIGHT; tiley += 32)
            {
                for (tilex = 0; tilex < WIDTH; tilex += 32)
                {
                    unsigned char tilebuf[32 * 32 * 2];
                    uint32_t tx, ty;
                    for (ty = 0; ty < 32; ty++)
                    {
                        for (tx = 0; tx < 32; tx++)
                        {
                            const unsigned char *src = plane +
                                ((size_t)(tiley + ty) * WIDTH + tilex + tx) *
                                    bytes_per_sample;
                            memcpy(tilebuf +
                                       ((size_t)ty * 32 + tx) * bytes_per_sample,
                                   src, bytes_per_sample);
                        }
                    }
                    if (TIFFWriteTile(tif, tilebuf, tilex, tiley, 0, s) < 0)
                    {
                        free(plane);
                        TIFFClose(tif);
                        return 0;
                    }
                }
            }
        }
        else
        {
            for (y = 0; y < HEIGHT; y++)
            {
                if (TIFFWriteScanline(tif,
                                      plane + (size_t)y * planerowsize, y,
                                      s) < 0)
                {
                    free(plane);
                    TIFFClose(tif);
                    return 0;
                }
            }
        }
        free(plane);
    }
    TIFFClose(tif);
    return 1;
}

/*
 * Read back a separate-planar uncompressed image and verify every sample
 * against the deterministic pattern.  Returns 1 on match.
 */
static int check_pattern(const char *path)
{
    TIFF *tif = TIFFOpen(path, "r");
    uint32_t w = 0, h = 0, x, y;
    uint16_t bps = 0, spp = 0, planar = 0, photometric = 0;
    tsample_t s;
    int ok = 1;
    int tiled;

    if (tif == NULL)
    {
        fprintf(stderr, "can not open %s\n", path);
        return 0;
    }
    TIFFGetField(tif, TIFFTAG_IMAGEWIDTH, &w);
    TIFFGetField(tif, TIFFTAG_IMAGELENGTH, &h);
    TIFFGetField(tif, TIFFTAG_BITSPERSAMPLE, &bps);
    TIFFGetField(tif, TIFFTAG_SAMPLESPERPIXEL, &spp);
    TIFFGetField(tif, TIFFTAG_PLANARCONFIG, &planar);
    TIFFGetField(tif, TIFFTAG_PHOTOMETRIC, &photometric);
    if (w != WIDTH || h != HEIGHT || spp != SPP ||
        planar != PLANARCONFIG_SEPARATE || (bps != 8 && bps != 16))
    {
        fprintf(stderr,
                "%s: unexpected geometry w=%" PRIu32 " h=%" PRIu32
                " bps=%" PRIu16 " spp=%" PRIu16 " planar=%" PRIu16 "\n",
                path, w, h, bps, spp, planar);
        TIFFClose(tif);
        return 0;
    }
    /* RGB inputs must round-trip as RGB (no photometric conversion). */
    if (photometric != PHOTOMETRIC_RGB)
    {
        fprintf(stderr, "%s: unexpected photometric %" PRIu16 "\n", path,
                photometric);
        TIFFClose(tif);
        return 0;
    }
    tiled = TIFFIsTiled(tif);
    for (s = 0; ok && s < SPP; s++)
    {
        unsigned int bytes_per_sample = bps / 8;
        unsigned char *rowbuf =
            (unsigned char *)malloc((size_t)WIDTH * bytes_per_sample);
        if (rowbuf == NULL)
        {
            TIFFClose(tif);
            return 0;
        }
        for (y = 0; ok && y < HEIGHT; y++)
        {
            if (tiled)
            {
                /* read tile row segments and stitch the scanline */
                uint32_t tilex;
                uint32_t tw = 0, th = 0;
                unsigned char *tilebuf;
                TIFFGetField(tif, TIFFTAG_TILEWIDTH, &tw);
                TIFFGetField(tif, TIFFTAG_TILELENGTH, &th);
                if (tw == 0 || th == 0 || tw > WIDTH || th > HEIGHT)
                {
                    ok = 0;
                    break;
                }
                tilebuf = (unsigned char *)malloc((size_t)tw * th *
                                                  bytes_per_sample);
                if (tilebuf == NULL)
                {
                    ok = 0;
                    break;
                }
                for (tilex = 0; tilex < WIDTH; tilex += tw)
                {
                    uint32_t tx, ntx = WIDTH - tilex < tw ? WIDTH - tilex : tw;
                    if (TIFFReadTile(tif, tilebuf, tilex, y - (y % th), 0,
                                     s) < 0)
                    {
                        ok = 0;
                        break;
                    }
                    for (tx = 0; tx < ntx; tx++)
                    {
                        memcpy(rowbuf + ((size_t)tilex + tx) * bytes_per_sample,
                               tilebuf +
                                   ((size_t)(y % th) * tw + tx) *
                                       bytes_per_sample,
                               bytes_per_sample);
                    }
                }
                free(tilebuf);
                if (!ok)
                    break;
            }
            else
            {
                if (TIFFReadScanline(tif, rowbuf, y, s) < 0)
                {
                    ok = 0;
                    break;
                }
            }
            for (x = 0; ok && x < WIDTH; x++)
            {
                unsigned int expect = pattern_value(s, x, y, bps);
                unsigned int got;
                const unsigned char *p =
                    rowbuf + (size_t)x * bytes_per_sample;
                if (bytes_per_sample == 1)
                    got = p[0];
                else
                    got = (unsigned int)p[0] | ((unsigned int)p[1] << 8);
                if (got != expect)
                {
                    fprintf(stderr,
                            "%s: pixel mismatch sample %" PRIu16
                            " x=%" PRIu32 " y=%" PRIu32
                            ": got %u expected %u\n",
                            path, s, x, y, got, expect);
                    ok = 0;
                    break;
                }
            }
        }
        free(rowbuf);
    }
    TIFFClose(tif);
    return ok;
}

static int run_tiffcp(const char *args, const char *in, const char *out)
{
    char cmd[1024];
    int rc;
    snprintf(cmd, sizeof(cmd), "\"%s\" %s \"%s\" \"%s\"", TIFFCP_PATH, args,
             in, out);
    rc = system(cmd);
    if (rc != 0)
    {
        fprintf(stderr, "command failed (%d): %s\n", rc, cmd);
        return 0;
    }
    return 1;
}

static void run_cell(const char *name, const char *args, const char *in,
                     const char *out)
{
    printf("=== %s ===\n", name);
    fflush(stdout);
    if (!run_tiffcp(args, in, out))
    {
        test_failed = 1;
        return;
    }
    if (!check_pattern(out))
    {
        fprintf(stderr, "FAIL: %s\n", name);
        fflush(stdout);
        fflush(stderr);
        test_failed = 1;
    }
    else
    {
        printf("PASS: %s\n", name);
        fflush(stdout);
    }
}

int main(void)
{
    /* inputs: separate-planar RGB, deterministic pattern */
    if (!write_reference("tcp-ms-16-strips.tif", 0, 16, 21) ||
        !write_reference("tcp-ms-16-tiles.tif", 1, 16, 21) ||
        !write_reference("tcp-ms-8-strips.tif", 0, 8, 21) ||
        !write_reference("tcp-ms-8-tiles.tif", 1, 8, 21))
    {
        fprintf(stderr, "FAIL: can not write reference images\n");
        return 1;
    }
    if (!check_pattern("tcp-ms-16-strips.tif") ||
        !check_pattern("tcp-ms-16-tiles.tif") ||
        !check_pattern("tcp-ms-8-strips.tif") ||
        !check_pattern("tcp-ms-8-tiles.tif"))
    {
        fprintf(stderr, "FAIL: reference image readback\n");
        return 1;
    }

    /* the three suspect sites, 16-bit (corrupt before the fix) */
    run_cell("16-bit strips->tiles (readSeparateStripsIntoBuffer)",
             "-c none -t -w 32 -l 32", "tcp-ms-16-strips.tif",
             "tcp-ms-16-out-tiles.tif");
    run_cell("16-bit tiles->strips (writeBufferToSeparateStrips)",
             "-c none -s", "tcp-ms-16-tiles.tif",
             "tcp-ms-16-out-strips.tif");
    run_cell("16-bit tiles->tiles new size (writeBufferToSeparateTiles)",
             "-c none -t -w 16 -l 16", "tcp-ms-16-tiles.tif",
             "tcp-ms-16-out-tiles16.tif");

    /* 8-bit controls (pass before and after the fix) */
    run_cell("8-bit strips->tiles control", "-c none -t -w 32 -l 32",
             "tcp-ms-8-strips.tif", "tcp-ms-8-out-tiles.tif");
    run_cell("8-bit tiles->strips control", "-c none -s",
             "tcp-ms-8-tiles.tif", "tcp-ms-8-out-strips.tif");
    run_cell("8-bit tiles->tiles new size control", "-c none -t -w 16 -l 16",
             "tcp-ms-8-tiles.tif", "tcp-ms-8-out-tiles16.tif");

    if (test_failed)
    {
        fprintf(stderr, "test FAILED\n");
        fflush(stdout);
        fflush(stderr);
        return 1;
    }
    printf("test OK\n");
    fflush(stdout);
    return 0;
}
