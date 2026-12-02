/*
 * test_pixarlog_stale_tags.c -- regression test for heap OOB read in
 * directory writer caused by stale BPS-sized tags after PixarLogClose
 * normalizes BitsPerSample to 8.
 *
 * When PixarLogClose changes BPS from a lower value (1 or 4) to 8,
 * ColorMap and TransferFunction tables sized for the old BPS become
 * too small.  The fix invalidates them before the directory is written.
 *
 * The directory writer writes as many entries as were stored, so without
 * the fix the file gets a table whose count is wrong for BPS=8, which the
 * reader then ignores.  The test therefore checks the written IFD itself.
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

/* Scan the first IFD of a little-endian classic TIFF file for a tag.
 * Return 1 if present, 0 if absent, -1 if the file cannot be parsed. */
static int ifd_has_tag(const char *path, uint16_t tag)
{
    unsigned char hdr[8];
    unsigned char entry[12];
    uint32_t off;
    uint16_t nentries;
    int found = 0;
    FILE *f = fopen(path, "rb");
    if (!f)
        return -1;
    if (fread(hdr, 1, sizeof(hdr), f) != sizeof(hdr) || hdr[0] != 'I' ||
        hdr[1] != 'I' || hdr[2] != 42 || hdr[3] != 0)
    {
        fclose(f);
        return -1;
    }
    off = (uint32_t)hdr[4] | ((uint32_t)hdr[5] << 8) |
          ((uint32_t)hdr[6] << 16) | ((uint32_t)hdr[7] << 24);
    if (fseek(f, (long)off, SEEK_SET) != 0 || fread(hdr, 1, 2, f) != 2)
    {
        fclose(f);
        return -1;
    }
    nentries = (uint16_t)(hdr[0] | (hdr[1] << 8));
    for (uint16_t i = 0; i < nentries; i++)
    {
        if (fread(entry, 1, sizeof(entry), f) != sizeof(entry))
        {
            fclose(f);
            return -1;
        }
        if ((uint16_t)(entry[0] | (entry[1] << 8)) == tag)
            found = 1;
    }
    fclose(f);
    return found;
}

/* Return 0 on success, 1 on failure. */
static int test_pixarlog_lowbps(int use_colormap, uint16_t bps)
{
    const char *tag_name = use_colormap ? "cmap" : "tf";
    TIFF *tif = TIFFOpen(fname, "wl");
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

    /* PIXARLOGDATAFMT_8BIT input is one byte per sample, independent of
     * the low BitsPerSample tag, which TIFFStripSize() would use. */
    tmsize_t sz = (tmsize_t)w * h;
    unsigned char *buf = (unsigned char *)calloc(1, (size_t)sz);
    if (!buf)
    {
        TIFFClose(tif);
        return 1;
    }
    tmsize_t written = TIFFWriteEncodedStrip(tif, 0, buf, sz);
    free(buf);
    if (written != sz)
    {
        fprintf(stderr,
                "  %s-bps%u: TIFFWriteEncodedStrip wrote %lld of %lld bytes\n",
                tag_name, bps, (long long)written, (long long)sz);
        TIFFClose(tif);
        return 1;
    }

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

    int in_ifd = ifd_has_tag(fname, use_colormap ? TIFFTAG_COLORMAP
                                                 : TIFFTAG_TRANSFERFUNCTION);
    if (in_ifd != 0)
    {
        fprintf(stderr, "  %s-bps%u: %s\n", tag_name, bps,
                in_ifd < 0 ? "cannot parse the written IFD"
                           : "table written although BPS changed to 8");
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
        fprintf(stderr,
                "  %s-bps%u: expected BPS=8 after PixarLogClose, got "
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
    if (!TIFFIsCODECConfigured(COMPRESSION_PIXARLOG))
    {
        printf("PixarLog codec not configured; skipping test\n");
        return 0;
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
