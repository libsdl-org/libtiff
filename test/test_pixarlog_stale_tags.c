/*
 * test_pixarlog_stale_tags.c -- regression test for heap OOB read in
 * directory writer caused by stale BPS-sized tags after PixarLogClose
 * normalizes BitsPerSample to 8.
 *
 * When PixarLogClose changes BPS from a lower value (1 or 4) to 8,
 * ColorMap and TransferFunction tables sized for the old BPS become
 * too small.  The fix invalidates them before the directory is written.
 *
 * Cases:
 *   tf-bps1:   TransferFunction with BPS=1, expected to be dropped
 *   tf-bps4:   TransferFunction with BPS=4, expected to be dropped
 *   cmap-bps1: ColorMap with BPS=1, expected to be dropped
 *   cmap-bps4: ColorMap with BPS=4, expected to be dropped
 */

#include "tif_config.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "tiffio.h"

#ifdef HAVE_UNISTD_H
#include <unistd.h>
#endif

static const char *fname = "test_pixarlog_stale_tags.tif";

/* Return 0 on success, 1 on failure. */
static int test_pixarlog_lowbps(int use_colormap, uint16_t bps)
{
    const char *tag_name = use_colormap ? "cmap" : "tf";
    TIFF *tif = TIFFOpen(fname, "w");
    if (!tif)
        return 1;

    uint32_t w = 64, h = 4;
    TIFFSetField(tif, TIFFTAG_IMAGEWIDTH, w);
    TIFFSetField(tif, TIFFTAG_IMAGELENGTH, h);
    TIFFSetField(tif, TIFFTAG_SAMPLESPERPIXEL, 1);
    TIFFSetField(tif, TIFFTAG_PLANARCONFIG, PLANARCONFIG_CONTIG);
    TIFFSetField(tif, TIFFTAG_COMPRESSION, COMPRESSION_PIXARLOG);
    TIFFSetField(tif, TIFFTAG_PIXARLOGDATAFMT, PIXARLOGDATAFMT_8BIT);
    TIFFSetField(tif, TIFFTAG_BITSPERSAMPLE, bps);
    TIFFSetField(tif, TIFFTAG_PHOTOMETRIC,
                 use_colormap ? PHOTOMETRIC_PALETTE : PHOTOMETRIC_MINISBLACK);
    TIFFSetField(tif, TIFFTAG_ROWSPERSTRIP, h);

    uint32_t n = 1u << bps;
    uint16_t *table = (uint16_t *)calloc(n, sizeof(uint16_t));
    if (!table)
    {
        TIFFClose(tif);
        return 1;
    }
    for (uint32_t i = 0; i < n; i++)
        table[i] = (uint16_t)(i * 65535u / (n > 1 ? n - 1 : 1));

    int set_ok;
    if (use_colormap)
        set_ok = TIFFSetField(tif, TIFFTAG_COLORMAP, table, table, table);
    else
        set_ok = TIFFSetField(tif, TIFFTAG_TRANSFERFUNCTION, table);
    free(table);

    if (!set_ok)
    {
        TIFFClose(tif);
        return 1;
    }

    tmsize_t sz = TIFFStripSize(tif);
    unsigned char *buf =
        (unsigned char *)calloc(1, (size_t)(sz > 0 ? sz : 1));
    if (!buf)
    {
        TIFFClose(tif);
        return 1;
    }
    TIFFWriteEncodedStrip(tif, 0, buf, sz);
    free(buf);

    int wd = TIFFWriteDirectory(tif);
    TIFFClose(tif);

    if (!wd)
    {
        fprintf(stderr,
                "  %s-bps%u: TIFFWriteDirectory failed (expected on master "
                "without fix)\n",
                tag_name, bps);
        return 1;
    }

    tif = TIFFOpen(fname, "r");
    if (!tif)
        return 1;
    uint16_t out_bps = 0;
    TIFFGetField(tif, TIFFTAG_BITSPERSAMPLE, &out_bps);
    uint16_t *r, *g, *b;
    int has_table;
    if (use_colormap)
        has_table = TIFFGetField(tif, TIFFTAG_COLORMAP, &r, &g, &b);
    else
        has_table = TIFFGetField(tif, TIFFTAG_TRANSFERFUNCTION, &r, &g, &b);
    TIFFClose(tif);

    if (out_bps != 8)
    {
        fprintf(stderr, "  %s-bps%u: expected BPS=8 after PixarLogClose, got "
                        "%u\n",
                tag_name, bps, out_bps);
        return 1;
    }
    if (has_table)
    {
        fprintf(stderr,
                "  %s-bps%u: table should have been dropped (BPS changed from "
                "%u to 8)\n",
                tag_name, bps, bps);
        return 1;
    }
    return 0;
}

int main(void)
{
    /* Runtime check: skip when PixarLog support was not compiled in. */
    {
        TIFF *tif = TIFFOpen(fname, "w");
        if (!tif)
        {
            fprintf(stderr, "Cannot create temporary file\n");
            return 1;
        }
        TIFFSetField(tif, TIFFTAG_IMAGEWIDTH, 1);
        TIFFSetField(tif, TIFFTAG_IMAGELENGTH, 1);
        TIFFSetField(tif, TIFFTAG_SAMPLESPERPIXEL, 1);
        TIFFSetField(tif, TIFFTAG_BITSPERSAMPLE, 8);
        int ok = TIFFSetField(tif, TIFFTAG_COMPRESSION, COMPRESSION_PIXARLOG);
        TIFFClose(tif);
        unlink(fname);
        if (!ok)
        {
            fprintf(stderr, "PixarLog compression not supported; skipping\n");
            return 77;
        }
    }

    int failures = 0;
    struct
    {
        const char *name;
        int colormap;
        uint16_t bps;
    } cases[] = {
        {"tf-bps1", 0, 1},
        {"tf-bps4", 0, 4},
        {"cmap-bps1", 1, 1},
        {"cmap-bps4", 1, 4},
    };

    for (int i = 0; i < 4; i++)
    {
        int rc = test_pixarlog_lowbps(cases[i].colormap, cases[i].bps);
        if (rc != 0)
        {
            fprintf(stderr, "FAIL: %s\n", cases[i].name);
            failures++;
        }
        else
        {
            fprintf(stderr, "PASS: %s\n", cases[i].name);
        }
    }
    unlink(fname);
    return failures > 0 ? 1 : 0;
}
