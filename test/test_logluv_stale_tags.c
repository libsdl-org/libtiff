/*
 * test_logluv_stale_tags.c -- regression test for heap OOB read in
 * directory writer caused by stale BPS/SPP-sized tags after LogLuvClose
 * normalizes BitsPerSample/SamplesPerPixel.
 *
 * Cases:
 *   smin-raw:  LogLuv with SGILOGDATAFMT_RAW (SPP 1→3), SMin/SMax set
 *   cmap-float: LogLuv, BPS 8 + ColorMap(256), then DATAFMT_FLOAT (BPS 32→16)
 *   xfer-float: LogLuv, BPS 8 + TransferFunction(256), then DATAFMT_FLOAT
 *   smin-16bit: LogLuv with DATAFMT_16BIT (no change): SMin/SMax must survive
 *   setter:     SGILOGDATAFMT set after first strip should be rejected
 *   smin-logl-float: LogL with DATAFMT_FLOAT (BPS 32→16): SMin/SMax dropped
 */

#include "tif_config.h"
#include "tiffio.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#ifdef HAVE_UNISTD_H
#include <unistd.h>
#endif

static const char *fname = "test_logluv_stale_tags.tif";

static int test_smin_raw(void)
{
    TIFF *tif = TIFFOpen(fname, "w");
    if (!tif)
    {
        return 1;
    }
    TIFFSetField(tif, TIFFTAG_IMAGEWIDTH, 8);
    TIFFSetField(tif, TIFFTAG_IMAGELENGTH, 2);
    TIFFSetField(tif, TIFFTAG_ROWSPERSTRIP, 1);
    TIFFSetField(tif, TIFFTAG_PLANARCONFIG, PLANARCONFIG_CONTIG);
    TIFFSetField(tif, TIFFTAG_PHOTOMETRIC, PHOTOMETRIC_LOGLUV);
    TIFFSetField(tif, TIFFTAG_COMPRESSION, COMPRESSION_SGILOG);
    TIFFSetField(tif, TIFFTAG_SAMPLESPERPIXEL, 3);
    if (!TIFFSetField(tif, TIFFTAG_SGILOGDATAFMT, SGILOGDATAFMT_RAW))
    {
        TIFFClose(tif);
        return 1;
    }
    TIFFSetField(tif, TIFFTAG_SMINSAMPLEVALUE, 0.0);
    TIFFSetField(tif, TIFFTAG_SMAXSAMPLEVALUE, 1.0);

    tmsize_t sz = TIFFScanlineSize(tif);
    unsigned char *buf = (unsigned char *)calloc(1, (size_t)(sz > 0 ? sz : 1));
    for (uint32_t y = 0; y < 2; y++)
    {
        TIFFWriteEncodedStrip(tif, y, buf, sz);
    }
    free(buf);
    TIFFClose(tif);

    tif = TIFFOpen(fname, "r");
    if (!tif)
    {
        return 1;
    }
    uint16_t bps = 0, spp = 0;
    TIFFGetFieldDefaulted(tif, TIFFTAG_BITSPERSAMPLE, &bps);
    TIFFGetFieldDefaulted(tif, TIFFTAG_SAMPLESPERPIXEL, &spp);
    double dv;
    int has_smin = TIFFGetField(tif, TIFFTAG_SMINSAMPLEVALUE, &dv);
    TIFFClose(tif);

    if (has_smin)
    {
        fprintf(stderr, "smin-raw: SMin should have been dropped (SPP changed "
                        "from 1 to 3)\n");
        return 1;
    }
    return 0;
}

static int test_table_float(int use_colormap)
{
    TIFF *tif = TIFFOpen(fname, "w");
    if (!tif)
    {
        return 1;
    }
    TIFFSetField(tif, TIFFTAG_IMAGEWIDTH, 8);
    TIFFSetField(tif, TIFFTAG_IMAGELENGTH, 2);
    TIFFSetField(tif, TIFFTAG_ROWSPERSTRIP, 1);
    TIFFSetField(tif, TIFFTAG_PLANARCONFIG, PLANARCONFIG_CONTIG);
    TIFFSetField(tif, TIFFTAG_PHOTOMETRIC, PHOTOMETRIC_LOGLUV);
    TIFFSetField(tif, TIFFTAG_COMPRESSION, COMPRESSION_SGILOG);
    TIFFSetField(tif, TIFFTAG_SAMPLESPERPIXEL, 3);
    TIFFSetField(tif, TIFFTAG_BITSPERSAMPLE, 8);

    uint16_t table[256];
    for (int i = 0; i < 256; i++)
    {
        table[i] = (uint16_t)(i * 257);
    }
    if (use_colormap)
    {
        TIFFSetField(tif, TIFFTAG_COLORMAP, table, table, table);
    }
    else
    {
        TIFFSetField(tif, TIFFTAG_TRANSFERFUNCTION, table, table, table);
    }

    if (!TIFFSetField(tif, TIFFTAG_SGILOGDATAFMT, SGILOGDATAFMT_FLOAT))
    {
        TIFFClose(tif);
        return 1;
    }

    tmsize_t sz = TIFFScanlineSize(tif);
    unsigned char *buf = (unsigned char *)calloc(1, (size_t)(sz > 0 ? sz : 1));
    for (uint32_t y = 0; y < 2; y++)
    {
        TIFFWriteEncodedStrip(tif, y, buf, sz);
    }
    free(buf);
    TIFFClose(tif);

    tif = TIFFOpen(fname, "r");
    if (!tif)
    {
        return 1;
    }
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

    if (has_table)
    {
        fprintf(stderr, "%s-float: table should have been dropped\n",
                use_colormap ? "cmap" : "xfer");
        return 1;
    }
    return 0;
}

static int test_smin_16bit(void)
{
    TIFF *tif = TIFFOpen(fname, "w");
    if (!tif)
    {
        return 1;
    }
    TIFFSetField(tif, TIFFTAG_IMAGEWIDTH, 8);
    TIFFSetField(tif, TIFFTAG_IMAGELENGTH, 2);
    TIFFSetField(tif, TIFFTAG_ROWSPERSTRIP, 1);
    TIFFSetField(tif, TIFFTAG_PLANARCONFIG, PLANARCONFIG_CONTIG);
    TIFFSetField(tif, TIFFTAG_PHOTOMETRIC, PHOTOMETRIC_LOGLUV);
    TIFFSetField(tif, TIFFTAG_COMPRESSION, COMPRESSION_SGILOG);
    TIFFSetField(tif, TIFFTAG_SAMPLESPERPIXEL, 3);
    TIFFSetField(tif, TIFFTAG_SGILOGDATAFMT, SGILOGDATAFMT_16BIT);
    TIFFSetField(tif, TIFFTAG_SMINSAMPLEVALUE, 0.0);
    TIFFSetField(tif, TIFFTAG_SMAXSAMPLEVALUE, 1.0);

    tmsize_t sz = TIFFScanlineSize(tif);
    unsigned char *buf = (unsigned char *)calloc(1, (size_t)(sz > 0 ? sz : 1));
    for (uint32_t y = 0; y < 2; y++)
    {
        TIFFWriteEncodedStrip(tif, y, buf, sz);
    }
    free(buf);
    TIFFClose(tif);

    tif = TIFFOpen(fname, "r");
    if (!tif)
    {
        return 1;
    }
    double dv;
    int has_smin = TIFFGetField(tif, TIFFTAG_SMINSAMPLEVALUE, &dv);
    TIFFClose(tif);

    if (!has_smin)
    {
        fprintf(stderr,
                "smin-16bit: SMin should have survived (no BPS/SPP change)\n");
        return 1;
    }
    return 0;
}

static int test_setter_after_write(void)
{
    TIFF *tif = TIFFOpen(fname, "w");
    if (!tif)
    {
        return 1;
    }
    TIFFSetField(tif, TIFFTAG_IMAGEWIDTH, 8);
    TIFFSetField(tif, TIFFTAG_IMAGELENGTH, 2);
    TIFFSetField(tif, TIFFTAG_ROWSPERSTRIP, 1);
    TIFFSetField(tif, TIFFTAG_PLANARCONFIG, PLANARCONFIG_CONTIG);
    TIFFSetField(tif, TIFFTAG_PHOTOMETRIC, PHOTOMETRIC_LOGLUV);
    TIFFSetField(tif, TIFFTAG_COMPRESSION, COMPRESSION_SGILOG);
    TIFFSetField(tif, TIFFTAG_SAMPLESPERPIXEL, 3);
    TIFFSetField(tif, TIFFTAG_SGILOGDATAFMT, SGILOGDATAFMT_16BIT);

    tmsize_t sz = TIFFScanlineSize(tif);
    unsigned char *buf = (unsigned char *)calloc(1, (size_t)(sz > 0 ? sz : 1));
    TIFFWriteEncodedStrip(tif, 0, buf, sz);
    free(buf);

    int rc = TIFFSetField(tif, TIFFTAG_SGILOGDATAFMT, SGILOGDATAFMT_FLOAT);
    TIFFClose(tif);

    if (rc != 0)
    {
        fprintf(stderr, "setter: SGILOGDATAFMT should be rejected after first "
                        "strip\n");
        return 1;
    }
    return 0;
}

static int test_smin_logl_float(void)
{
    TIFF *tif = TIFFOpen(fname, "w");
    if (!tif)
    {
        return 1;
    }
    TIFFSetField(tif, TIFFTAG_IMAGEWIDTH, 8);
    TIFFSetField(tif, TIFFTAG_IMAGELENGTH, 2);
    TIFFSetField(tif, TIFFTAG_ROWSPERSTRIP, 1);
    TIFFSetField(tif, TIFFTAG_PLANARCONFIG, PLANARCONFIG_CONTIG);
    TIFFSetField(tif, TIFFTAG_PHOTOMETRIC, PHOTOMETRIC_LOGL);
    TIFFSetField(tif, TIFFTAG_COMPRESSION, COMPRESSION_SGILOG);
    TIFFSetField(tif, TIFFTAG_SAMPLESPERPIXEL, 1);
    /* Sets BitsPerSample 32 and SampleFormat IEEEFP; LogLuvClose resets
     * BitsPerSample to 16 before the directory is written. */
    if (!TIFFSetField(tif, TIFFTAG_SGILOGDATAFMT, SGILOGDATAFMT_FLOAT))
    {
        TIFFClose(tif);
        return 1;
    }
    TIFFSetField(tif, TIFFTAG_SMINSAMPLEVALUE, 0.0);
    TIFFSetField(tif, TIFFTAG_SMAXSAMPLEVALUE, 1.0);

    tmsize_t sz = TIFFScanlineSize(tif);
    if (sz != 8 * (tmsize_t)sizeof(float))
    {
        fprintf(stderr, "smin-logl-float: unexpected scanline size %ld\n",
                (long)sz);
        TIFFClose(tif);
        return 1;
    }
    float row[8];
    for (int x = 0; x < 8; x++)
    {
        row[x] = 0.125f * (float)(x + 1);
    }
    for (uint32_t y = 0; y < 2; y++)
    {
        if (TIFFWriteEncodedStrip(tif, y, row, sz) != sz)
        {
            fprintf(stderr, "smin-logl-float: write of strip %u failed\n",
                    (unsigned)y);
            TIFFClose(tif);
            return 1;
        }
    }
    TIFFClose(tif);

    tif = TIFFOpen(fname, "r");
    if (!tif)
    {
        return 1;
    }
    double dv;
    int has_smin = TIFFGetField(tif, TIFFTAG_SMINSAMPLEVALUE, &dv);
    int has_smax = TIFFGetField(tif, TIFFTAG_SMAXSAMPLEVALUE, &dv);
    TIFFClose(tif);

    if (has_smin || has_smax)
    {
        fprintf(stderr,
                "smin-logl-float: SMin/SMax should have been dropped (BPS "
                "changed from 32 to 16)\n");
        return 1;
    }
    return 0;
}

int main(void)
{
    int failures = 0;
    const char *names[] = {"smin-raw",   "cmap-float", "xfer-float",
                           "smin-16bit", "setter",     "smin-logl-float"};

    if (!TIFFIsCODECConfigured(COMPRESSION_SGILOG))
    {
        fprintf(stderr,
                "SGILog compression support is not configured: skipped\n");
        return 77;
    }

    for (int i = 0; i < 6; i++)
    {
        int rc;
        switch (i)
        {
            case 0:
                rc = test_smin_raw();
                break;
            case 1:
                rc = test_table_float(1);
                break;
            case 2:
                rc = test_table_float(0);
                break;
            case 3:
                rc = test_smin_16bit();
                break;
            case 4:
                rc = test_setter_after_write();
                break;
            case 5:
                rc = test_smin_logl_float();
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
