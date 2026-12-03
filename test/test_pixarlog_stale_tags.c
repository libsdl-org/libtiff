/*
 * test_pixarlog_stale_tags.c -- regression test for wrong-sized ColorMap and
 * TransferFunction tags written after PixarLogClose() forces BitsPerSample
 * to 8.
 *
 * PixarLogClose() rewrites BitsPerSample to 8 just before the directory is
 * written.  ColorMap and TransferFunction have 1<<BitsPerSample entries per
 * plane for the BitsPerSample in effect when they were set: increasing it
 * (1 or 4 to 8) causes an OOB read in the directory writer (see bugzilla
 * 2604), and decreasing it (16 to 8, for PIXARLOGDATAFMT_16BIT) writes a
 * tag sized for 16 bits next to BitsPerSample=8, which TIFFReadDirectory()
 * reports and ignores.  The fix invalidates the tags before the directory
 * is written.
 *
 * The directory writer writes as many entries as were stored, so the test
 * checks the written IFD itself as well as reading the file back.
 *
 * Cases:
 *   tf-bps1:    TransferFunction with BPS=1, expected to be dropped
 *   tf-bps4:    TransferFunction with BPS=4, expected to be dropped
 *   cmap-bps1:  ColorMap with BPS=1, expected to be dropped
 *   cmap-bps4:  ColorMap with BPS=4, expected to be dropped
 *   cmap-16bit: DATAFMT_16BIT (BPS 16 -> 8) + ColorMap(65536): dropped
 *   xfer-16bit: DATAFMT_16BIT (BPS 16 -> 8) + TransferFunction(65536): dropped
 *   cmap-8bit:  DATAFMT_8BIT (no change) + ColorMap(256): must survive
 *   xfer-8bit:  DATAFMT_8BIT (no change) + TransferFunction(256): must survive
 *
 * In every case, reading the file back must not produce any warning.
 */

#include "tif_config.h"

#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "tiffio.h"

#ifdef HAVE_UNISTD_H
#include <unistd.h>
#endif

static const char *fname = "test_pixarlog_stale_tags.tif";

static int warning_count;

static int count_warnings(TIFF *tif, void *user_data, const char *module,
                          const char *fmt, va_list ap)
{
    (void)tif;
    (void)user_data;
    (void)ap;
    /* Print the unexpanded format: -Wformat-nonliteral forbids vfprintf. */
    fprintf(stderr, "warning: %s: %s\n", module ? module : "(null)", fmt);
    warning_count++;
    return 1;
}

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
    {
        return -1;
    }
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
        {
            found = 1;
        }
    }
    fclose(f);
    return found;
}

/* A table set for a BitsPerSample lower than the 8 the codec forces.
 * Return 0 on success, 1 on failure. */
static int test_pixarlog_lowbps(int use_colormap, uint16_t bps)
{
    const char *tag_name = use_colormap ? "cmap" : "tf";
    TIFF *tif = TIFFOpen(fname, "wl");
    if (!tif)
    {
        return 1;
    }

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
    {
        table[i] = (uint16_t)(i * 65535u / (n > 1 ? n - 1 : 1));
    }

    int set_ok;
    if (use_colormap)
    {
        set_ok = TIFFSetField(tif, TIFFTAG_COLORMAP, table, table, table);
    }
    else
    {
        set_ok = TIFFSetField(tif, TIFFTAG_TRANSFERFUNCTION, table);
    }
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
    {
        return 1;
    }
    uint16_t out_bps = 0;
    TIFFGetField(tif, TIFFTAG_BITSPERSAMPLE, &out_bps);
    uint16_t *r, *g, *b;
    int has_table;
    if (use_colormap)
    {
        has_table = TIFFGetField(tif, TIFFTAG_COLORMAP, &r, &g, &b);
    }
    else
    {
        has_table = TIFFGetField(tif, TIFFTAG_TRANSFERFUNCTION, &r, &g, &b);
    }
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

/* A table set for the PIXARLOGDATAFMT_16BIT BitsPerSample of 16 must be
 * dropped when the codec forces 8; one set for PIXARLOGDATAFMT_8BIT keeps
 * BitsPerSample at 8 and must survive.  Return 0 on success, 1 on failure. */
static int test_table(int datafmt, int use_colormap, int expect_table,
                      const char *name)
{
    uint32_t entries = datafmt == PIXARLOGDATAFMT_16BIT ? 65536U : 256U;
    uint16_t *table;
    TIFF *tif = TIFFOpen(fname, "wl");
    if (!tif)
    {
        return 1;
    }
    TIFFSetField(tif, TIFFTAG_IMAGEWIDTH, 8);
    TIFFSetField(tif, TIFFTAG_IMAGELENGTH, 2);
    TIFFSetField(tif, TIFFTAG_ROWSPERSTRIP, 1);
    TIFFSetField(tif, TIFFTAG_SAMPLESPERPIXEL, 1);
    TIFFSetField(tif, TIFFTAG_PLANARCONFIG, PLANARCONFIG_CONTIG);
    TIFFSetField(tif, TIFFTAG_PHOTOMETRIC, PHOTOMETRIC_MINISBLACK);
    TIFFSetField(tif, TIFFTAG_COMPRESSION, COMPRESSION_PIXARLOG);
    if (!TIFFSetField(tif, TIFFTAG_PIXARLOGDATAFMT, datafmt))
    {
        TIFFClose(tif);
        return 1;
    }

    table = (uint16_t *)malloc(entries * sizeof(uint16_t));
    if (!table)
    {
        TIFFClose(tif);
        return 1;
    }
    for (uint32_t i = 0; i < entries; i++)
    {
        table[i] = (uint16_t)(entries == 256U ? i * 257U : i);
    }
    if (use_colormap)
    {
        if (!TIFFSetField(tif, TIFFTAG_COLORMAP, table, table, table))
        {
            fprintf(stderr, "%s: cannot set ColorMap\n", name);
            free(table);
            TIFFClose(tif);
            return 1;
        }
    }
    else
    {
        if (!TIFFSetField(tif, TIFFTAG_TRANSFERFUNCTION, table))
        {
            fprintf(stderr, "%s: cannot set TransferFunction\n", name);
            free(table);
            TIFFClose(tif);
            return 1;
        }
    }
    free(table);

    tmsize_t sz = TIFFScanlineSize(tif);
    unsigned char *buf = (unsigned char *)calloc(1, (size_t)(sz > 0 ? sz : 1));
    if (!buf)
    {
        TIFFClose(tif);
        return 1;
    }
    for (uint32_t y = 0; y < 2; y++)
    {
        if (TIFFWriteEncodedStrip(tif, y, buf, sz) != sz)
        {
            fprintf(stderr, "%s: cannot write strip %u\n", name, (unsigned)y);
            free(buf);
            TIFFClose(tif);
            return 1;
        }
    }
    free(buf);
    TIFFClose(tif);

    int in_ifd = ifd_has_tag(fname, use_colormap ? TIFFTAG_COLORMAP
                                                 : TIFFTAG_TRANSFERFUNCTION);
    if (in_ifd < 0)
    {
        fprintf(stderr, "%s: cannot parse the written IFD\n", name);
        return 1;
    }
    if (in_ifd != expect_table)
    {
        fprintf(stderr, "%s: table %s the written IFD\n", name,
                expect_table ? "missing from" : "present in");
        return 1;
    }

    TIFFOpenOptions *opts = TIFFOpenOptionsAlloc();
    if (!opts)
    {
        return 1;
    }
    TIFFOpenOptionsSetWarningHandlerExtR(opts, count_warnings, NULL);
    warning_count = 0;
    tif = TIFFOpenExt(fname, "r", opts);
    TIFFOpenOptionsFree(opts);
    if (!tif)
    {
        return 1;
    }
    uint16_t bps = 0;
    uint16_t *r, *g, *b;
    int has_table;
    TIFFGetFieldDefaulted(tif, TIFFTAG_BITSPERSAMPLE, &bps);
    if (use_colormap)
    {
        has_table = TIFFGetField(tif, TIFFTAG_COLORMAP, &r, &g, &b);
    }
    else
    {
        has_table = TIFFGetField(tif, TIFFTAG_TRANSFERFUNCTION, &r, &g, &b);
    }
    TIFFClose(tif);

    if (bps != 8)
    {
        fprintf(stderr, "%s: BitsPerSample is %u, expected 8\n", name,
                (unsigned)bps);
        return 1;
    }
    if (warning_count != 0)
    {
        fprintf(stderr,
                "%s: %d warning(s) reading the directory back; a "
                "wrong-sized %s was written\n",
                name, warning_count,
                use_colormap ? "ColorMap" : "TransferFunction");
        return 1;
    }
    if (expect_table && !has_table)
    {
        fprintf(stderr,
                "%s: table should have survived (no BitsPerSample change)\n",
                name);
        return 1;
    }
    if (!expect_table && has_table)
    {
        fprintf(stderr, "%s: table should have been dropped\n", name);
        return 1;
    }
    return 0;
}

int main(void)
{
    int failures = 0;

    if (!TIFFIsCODECConfigured(COMPRESSION_PIXARLOG))
    {
        fprintf(stderr,
                "PixarLog compression support is not configured: skipped\n");
        return 77;
    }

    struct
    {
        const char *name;
        int colormap;
        uint16_t bps;
    } lowbps_cases[] = {
        {"tf-bps1", 0, 1},
        {"tf-bps4", 0, 4},
        {"cmap-bps1", 1, 1},
        {"cmap-bps4", 1, 4},
    };

    for (int i = 0; i < 4; i++)
    {
        int rc =
            test_pixarlog_lowbps(lowbps_cases[i].colormap, lowbps_cases[i].bps);
        if (rc != 0)
        {
            fprintf(stderr, "FAIL: %s\n", lowbps_cases[i].name);
            failures++;
        }
        else
        {
            fprintf(stderr, "PASS: %s\n", lowbps_cases[i].name);
        }
    }

    const char *table_names[] = {"cmap-16bit", "xfer-16bit", "cmap-8bit",
                                 "xfer-8bit"};
    for (int i = 0; i < 4; i++)
    {
        int rc;
        switch (i)
        {
            case 0:
                rc = test_table(PIXARLOGDATAFMT_16BIT, 1, 0, table_names[i]);
                break;
            case 1:
                rc = test_table(PIXARLOGDATAFMT_16BIT, 0, 0, table_names[i]);
                break;
            case 2:
                rc = test_table(PIXARLOGDATAFMT_8BIT, 1, 1, table_names[i]);
                break;
            case 3:
                rc = test_table(PIXARLOGDATAFMT_8BIT, 0, 1, table_names[i]);
                break;
            default:
                rc = 1;
                break;
        }

        if (rc != 0)
        {
            fprintf(stderr, "FAIL: %s\n", table_names[i]);
            failures++;
        }
        else
        {
            fprintf(stderr, "PASS: %s\n", table_names[i]);
        }
    }
    unlink(fname);
    return failures > 0 ? 1 : 0;
}
