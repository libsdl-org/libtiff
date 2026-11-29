/*
 * test_pixarlog_stale_tags.c -- regression test for wrong-sized ColorMap and
 * TransferFunction tags written after PixarLogClose() forces BitsPerSample
 * to 8.
 *
 * PixarLogClose() rewrites BitsPerSample to 8 just before the directory is
 * written.  A ColorMap or TransferFunction installed for the application's
 * BitsPerSample (16 for PIXARLOGDATAFMT_16BIT) keeps its stored count, so
 * without cancelling it the file gets a tag sized for 16 bits next to
 * BitsPerSample=8, which TIFFReadDirectory() reports and ignores.
 *
 * Cases:
 *   cmap-16bit: DATAFMT_16BIT (BPS 16 -> 8) + ColorMap(65536): dropped
 *   xfer-16bit: DATAFMT_16BIT (BPS 16 -> 8) + TransferFunction(65536): dropped
 *   cmap-8bit:  DATAFMT_8BIT (no change) + ColorMap(256): must survive
 *   xfer-8bit:  DATAFMT_8BIT (no change) + TransferFunction(256): must survive
 *
 * In every case, reading the file back must not produce any warning.
 */

#include "tif_config.h"
#include "tiffio.h"
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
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

static int test_table(int datafmt, int use_colormap, int expect_table,
                      const char *name)
{
    uint32_t entries = datafmt == PIXARLOGDATAFMT_16BIT ? 65536U : 256U;
    uint16_t *table;
    TIFF *tif = TIFFOpen(fname, "w");
    if (!tif)
        return 1;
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
        table[i] = (uint16_t)(entries == 256U ? i * 257U : i);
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

    TIFFOpenOptions *opts = TIFFOpenOptionsAlloc();
    if (!opts)
        return 1;
    TIFFOpenOptionsSetWarningHandlerExtR(opts, count_warnings, NULL);
    warning_count = 0;
    tif = TIFFOpenExt(fname, "r", opts);
    TIFFOpenOptionsFree(opts);
    if (!tif)
        return 1;
    uint16_t bps = 0;
    uint16_t *r, *g, *b;
    int has_table;
    TIFFGetFieldDefaulted(tif, TIFFTAG_BITSPERSAMPLE, &bps);
    if (use_colormap)
        has_table = TIFFGetField(tif, TIFFTAG_COLORMAP, &r, &g, &b);
    else
        has_table = TIFFGetField(tif, TIFFTAG_TRANSFERFUNCTION, &r, &g, &b);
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
    const char *names[] = {"cmap-16bit", "xfer-16bit", "cmap-8bit",
                           "xfer-8bit"};

    if (!TIFFIsCODECConfigured(COMPRESSION_PIXARLOG))
    {
        fprintf(stderr,
                "PixarLog compression support is not configured: skipped\n");
        return 77;
    }

    for (int i = 0; i < 4; i++)
    {
        int rc;
        switch (i)
        {
            case 0:
                rc = test_table(PIXARLOGDATAFMT_16BIT, 1, 0, names[i]);
                break;
            case 1:
                rc = test_table(PIXARLOGDATAFMT_16BIT, 0, 0, names[i]);
                break;
            case 2:
                rc = test_table(PIXARLOGDATAFMT_8BIT, 1, 1, names[i]);
                break;
            case 3:
                rc = test_table(PIXARLOGDATAFMT_8BIT, 0, 1, names[i]);
                break;
            default:
                rc = 1;
                break;
        }

        if (rc != 0)
        {
            fprintf(stderr, "FAIL: %s\n", names[i]);
            failures++;
        }
        else
        {
            fprintf(stderr, "PASS: %s\n", names[i]);
        }
    }
    unlink(fname);
    return failures > 0 ? 1 : 0;
}
